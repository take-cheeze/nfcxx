// The instruction selection for C-SKY's CK803 (the walk is isel.h's), behind soften and split_longs: every value is a word. Instructions
// have three operands; addresses are a register and a multiple of the access's size, or two registers, one of them shifted; a comparison
// sets the bit C, for a jump or a value.
#include "isel.h"

namespace cg {

namespace {

constexpr Sel::Regs Abiv2{0, 0, 0, 12, {0, 1}, {0, 1}, bits(0, 3) | bit(12), true, 16, true, 0, 1};

struct CskySel : Sel {
  CskySel(Module &mod, Fn &fn, Pool &p) : Sel(mod, fn, p, &Mcsky) { rg = &Abiv2, most = 64;
    // (they keep all registers, and what comes back finds the frame by r8)
    for (int32_t b : f.order)
      for (const Ins &i : f.blk[b].ins)
        if (i.op == Call && i.a < 0 && f.con[~i.a].sym >= 0)
          if (const std::string &s = m.syms[f.con[~i.a].sym]; s == "__pathb_bsetjmp" || s == "__pathb_unwind_init") mf.dynamic = true;
  }

  bool num(Ref r, int64_t *v) const {
    if (!f.isnum(r)) return false;
    *v = (int32_t)f.num(r);
    return true;
  }
  Ins *only(Ref r) {   // what makes R, when it is read here only
    Ins *d = def(r);
    return d && !need[r] && obj[r] < 0 && f.tmp[r].nuse == 1 && f.tmp[r].blk == cb ? d : nullptr;
  }

  // ---- addresses

  static bool reach(int64_t d, int size) {   // size 0: at multiples of 4 up to 256 behind it
    if (!size) return d >= 0 && d < 3800 && d % 4 == 0;
    return d >= 0 && d % size == 0 && d / size < 4096;
  }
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
      disp = (int32_t)(disp + c.v);
      c.v = 0;
      if (c.sym < 0 || !reach(disp, size)) c.v = disp, disp = 0;   // (else the symbol alone: its literal serves others too)
      a.base = use(f.addcon(c), W);
      a.disp = disp;
      return a;
    }
    if (disp) {
      if (!reach(disp, size)) b = r, disp = 0;
      a.base = use(b, W);
      a.disp = disp;
      return a;
    }
    Ins *d = size ? def(b) : nullptr;
    if (!d || d->op != Add || d->a < 0 || d->b < 0 || !foldable(b, d)) {
      a.base = use(b, W);
      return a;
    }
    a.scale = 1;
    Ref x = d->a, y = d->b;
    if (!scaled(y, a)) std::swap(x, y), scaled(y, a) || (std::swap(x, y), false);
    a.base = use(x, W);
    a.index = a.scale == 1 ? use(y, W) : (need[a.index] = 1, a.index);
    return a;
  }
  bool scaled(Ref y, Mem &t) {   // y as an index with a shift
    Ins *e = obj[y] < 0 ? def(y) : nullptr;
    if (!e || e->op != Shl || !f.isnum(e->b) || f.num(e->b) < 1 || f.num(e->b) > 3 || e->a <= 0 || obj[e->a] >= 0 || !foldable(y, e)) return false;
    t.index = e->a;
    t.scale = (uint8_t)(1 << f.num(e->b));
    return true;
  }

  // ---- comparisons

  // A comparison with a number that has an immediate: only equality, less, and not less are left, also with 0 (signed).
  static bool immediate(uint8_t &cc, int64_t &v) {
    switch (cc) {
      case CcE: case CcNE: return v >= 0 && v <= 65535;
      case CcLE: case CcG:
        if (v < -1 || v > 65535) return false;
        cc = cc == CcLE ? CcL : CcGE;
        v++;
        return true;
      case CcL: case CcGE: return v >= 0 && v <= 65536;
      case CcBE: case CcA:
        if ((uint32_t)v > 65535) return false;
        cc = cc == CcBE ? CcB : CcAE;
        v++;
        return true;
      case CcB: case CcAE: return (uint32_t)v >= 1 && (uint32_t)v <= 65536;
    }
    return false;
  }
  void operands(MIns &o, Ref a, Ref b, uint8_t cc) {
    int64_t v = 0;
    if (num(b, &v) && immediate(cc, v)) o.hasimm = true, o.imm = v;
    else o.b = use(b, W);
    o.a = use(a, W);
    o.cc = cc;
  }
  uint8_t condition(Ref r, int32_t) override {   // of the jump at the block's end
    Ins *d = def(r);
    MIns o = make(MCmp, W);
    bool here = d && (f.tmp[r].blk == cb || f.tmp[r].nuse == 1);
    if (here && d->op == Cmp) {
      Ins *e = d->cc == CcE || d->cc == CcNE ? f.isnum(d->b) && f.num(d->b) == 0 ? only(d->a) : nullptr : nullptr;
      if (e && bit1(o, e)) {
        o.cc = d->cc;
      } else
        operands(o, d->a, d->b, d->cc);
      out(o);
      return o.cc;
    }
    if (here && d->op == Fpw && d->cc >= FpEq && d->cc <= FpOr) {
      o.afp = true;
      o.alu = d->cc;
      o.b = use(d->b, W);
      o.a = use(d->a, W);
      out(o);
      return CcNE;
    }
    if (!(here && f.tmp[r].nuse == 1 && !need[r] && bit1(o, d))) {
      o.hasimm = true;
      o.a = use(r, W);
    }
    out(o);
    return CcNE;
  }
  bool bit1(MIns &o, const Ins *d) {   // a test of one bit
    int64_t v = 0;
    if (d->op != And || !num(d->b, &v) || !(uint32_t)v || ((uint32_t)v & ((uint32_t)v - 1))) return false;
    o.size = (uint8_t)(__builtin_ctz((uint32_t)v) + 1);
    o.a = use(d->a, W);
    return true;
  }
  void select1(MIns &, const Ins &) override { throw Refuse{"a conditional move"}; }

  // ---- instructions

  void binary(uint8_t op, uint8_t alu, int32_t to, int32_t a, int32_t b) {
    MIns o = make(op, W, to);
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
      if (v >= -4096 && v <= 4096) return withimm(MAdd, 0, i.to, a, v);
    }
    if (a < 0 && b < 0) throw Refuse{"a sum of symbols"};
    if (a > 0 && b > 0) {   // a + (b << 1, 2 or 3)
      Mem t;
      Ref x = a, y = b;
      if (!(only(y) && scaled(y, t))) std::swap(x, y);
      if (t.index || (only(y) && scaled(y, t))) {
        MIns o = make(MAdd, W, i.to);
        o.size = t.scale;
        need[t.index] = 1;
        o.b = t.index;
        o.a = use(x, W);
        return out(o);
      }
    }
    int32_t y = use(b, W), x = use(a, W);
    binary(MAdd, 0, i.to, x, y);
  }
  void field(int32_t to, Ref a, int from, int bits, bool sign) {
    MIns o = make(MBfx, W, to);
    o.imm = from;
    o.size = (uint8_t)bits;
    o.sign = sign;
    o.a = use(a, W);
    out(o);
  }
  static bool one(uint32_t v) { return v && !(v & (v - 1)); }
  void alu(const Ins &i, uint8_t op) {
    Ref a = i.a, b = i.b;
    int64_t v = 0;
    if (op == AluSub) {
      if (num(b, &v) && v >= -4096 && v <= 4096) return withimm(MAdd, 0, i.to, a, -v);
      int32_t y = use(b, W), x = use(a, W);
      return binary(MAlu, op, i.to, x, y);
    }
    if (a < 0) std::swap(a, b);
    if (num(b, &v)) {
      uint32_t u = (uint32_t)v;
      if (op == AluAnd) {
        if (!(u & (u + 1))) {   // the low bits
          int w = __builtin_popcount(u);
          if (Ins *d = only(a); d && (d->op == Shr || d->op == Sar) && f.isnum(d->b) && d->a > 0)
            if (int s = (int)f.num(d->b) & 31; s + w <= 32) return field(i.to, d->a, s, w, false);
          if (w == 8 || w == 16) return extend(i.to, a, W, (uint8_t)(w / 8), false);
          return u < 4096 ? withimm(MAlu, op, i.to, a, v) : field(i.to, a, 0, w, false);
        }
        if (u < 4096 || ~u < 4096 || one(~u)) return withimm(MAlu, op, i.to, a, v);
      }
      if (op == AluOr && (u < 65536 || one(u))) return withimm(MAlu, op, i.to, a, v);
      if (op == AluXor && u < 4096) return withimm(MAlu, op, i.to, a, v);
      if (op == AluXor && v == -1) return binary(MUn, 1, i.to, use(a, W), 0);
    }
    int32_t y = use(b, W), x = use(a, W);
    binary(MAlu, op, i.to, x, y);
  }
  void multiply(const Ins &i) {
    int64_t v = 0;
    Ref a = i.a, b = i.b;
    if (a < 0) std::swap(a, b);
    if (num(b, &v) && (v == 3 || v == 5 || v == 9)) {   // a + (a << 1, 2 or 3)
      MIns o = make(MAdd, W, i.to);
      o.size = (uint8_t)(v - 1);
      o.a = o.b = use(a, W);
      return out(o);
    }
    int32_t y = use(b, W), x = use(a, W);
    binary(MAlu, AluImul, i.to, x, y);
  }

  void store(const Ins &i, int32_t) override {
    MIns o = make(MStore, W);
    o.size = i.size;
    Ref v = i.a;
    // the low bytes of an extended value are those of the value
    for (Ins *d = def(v); d && !need[v] && ((d->op == Ext && d->size >= i.size) || (d->op == And && f.isnum(d->b) && i.size < 4 && (~f.num(d->b) & ((1ll << (8 * i.size)) - 1)) == 0)) && d->a > 0; d = def(v)) v = d->a;
    o.a = use(v, W);
    o.mem = address(i.b, i.size);
    out(o);
  }
  bool immstore(int64_t) const override { return false; }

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

  // The arguments are the words of one array, which begins with the address of a result of more than 8 bytes: the first four are in
  // registers, the others on the stack.
  bool inmem(const Type &t) const override { return t.size > 8; }
  std::vector<Place> places(const ArgTypes &args, bool hidden, Taken *tk) override {
    uint32_t w = hidden;
    std::vector<Place> out;
    for (auto &a : args) {
      Place p;
      uint32_t size = a.second >= 0 ? m.types[a.second].size : 4, n = (size + 3) / 4, k = 0;
      if (size > 0x7fff0000) throw Refuse{"an aggregate of that size"};
      for (; k < n && w + k < 4; k++) p.add((int)(w + k), L, 4 * k, std::min(size - 4 * k, 4u));
      if (k < n) p.off = (int32_t)(4 * (w + k - 4)), p.rest = 4 * k;
      w += n;
      out.push_back(p);
    }
    *tk = {(int)std::min(w, 4u), 0, w > 4 ? 4 * (w - 4) : 0};
    return out;
  }
  Place result(const Type &t) override {
    Place p;
    for (uint32_t k = 0; k < t.size; k += 4) p.add((int)k / 4, L, k, std::min(t.size - k, 4u));
    return p;
  }

  bool below32(Ref r) {   // a count that needs no mask
    Ins *d = def(r);
    int64_t v = 0;
    return d && ((d->op == And && num(d->b, &v) && v >= 0 && v < 32) || (d->op == Cmp));
  }
  void operation(const Ins &i, int32_t p) override {
    switch (i.op) {
      case Vastart: {
        MIns st = make(MStore, W), la = make(MLea, W, newv(W));
        st.size = 4;
        st.a = la.d;
        st.mem = address(i.a, 4);
        la.mem.on = true;
        la.mem.slot = mf.vaint < 4 ? mf.vaobj : over;
        la.mem.disp = mf.vaint < 4 ? 4 * mf.vaint : 0;
        push(st);
        push(la);
        return flush();
      }
      case Add: return add(i);
      case Sub: return alu(i, AluSub);
      case And: return alu(i, AluAnd);
      case Or: return alu(i, AluOr);
      case Xor: return alu(i, AluXor);
      case Mul: return multiply(i);
      case Div: case Rem: case Udiv: case Urem: {
        MIns o = make(MDiv, W, i.to);
        o.sign = i.op == Div || i.op == Rem;
        o.alu = i.op == Rem || i.op == Urem;
        o.b = use(i.b, W);
        o.a = use(i.a, W);
        return out(o);
      }
      case Neg: return binary(MUn, 0, i.to, use(i.a, W), 0);
      case Shl: case Shr: case Sar: {
        int64_t v;
        if (num(i.b, &v)) {
          int s = (int)v & 31;
          if (Ins *d = i.op != Shl ? only(i.a) : nullptr; d && d->op == Shl && f.isnum(d->b) && d->a > 0)
            if (int l = (int)f.num(d->b) & 31; l <= s && s) return field(i.to, d->a, s - l, 32 - s, i.op == Sar);
          return shift(i.to, i.a, W, i.op, s);
        }
        bool less = below32(i.b);
        int32_t y = use(i.b, W);
        MIns o = make(MShift, W, i.to);
        o.alu = i.op;
        o.size = less;   // (else the count is masked: the machine takes 6 bits of it)
        o.b = y;
        o.a = use(i.a, W);
        return out(o);
      }
      case Cmp: {
        MIns o = make(MSet, W, i.to);
        operands(o, i.a, i.b, i.cc);
        return out(o);
      }
      case Load: case Vload: return load(i.to, i, i.sign);
      case Ext:
        if (Ins *l = loaded(i.a, p); l && l->size == i.size) return load(i.to, *l, i.sign);
        return extend(i.to, i.a, W, i.size, i.sign);
      case Copy: case Cast: {
        MIns o = make(MMov, W, i.to);
        o.a = use(i.a, W);
        return out(o);
      }
      case Fpw: {
        MIns o = make(MFpw, W, i.to);
        o.alu = i.cc;
        if (i.b) o.b = use(i.b, W);
        o.a = use(i.a, W);
        return out(o);
      }
    }
    throw Refuse{"an operation without a selection (" + std::to_string(i.op) + ")"};
  }
  void load(int32_t to, const Ins &l, bool sign) {
    MIns o = make(MLoad, W, to);
    o.size = l.size;
    o.sign = sign && l.size < 4;
    o.mem = address(l.a, l.size);
    out(o);
  }
};

}  // namespace

std::unique_ptr<Sel> csky_sel(Module &m, Fn &f, Pool &pool) { return std::make_unique<CskySel>(m, f, pool); }

}  // namespace cg
