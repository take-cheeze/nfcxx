// The instruction selection for riscv64 (the walk is isel.h's), rv64gc: numbers of 12 bits, addresses of a register and such a number, no
// flags, no conditional moves. opt.cpp's widths() has made every change of a value's width an instruction, so an operand's class tells
// nothing here: a register always has a w value with its sign extended.
#include "isel.h"

namespace cg {

namespace {

constexpr int A0 = 10, FA0 = FP0 + 10;
constexpr Sel::Regs Lp64d{A0, FA0, A0, 30, {A0, A0 + 1}, {5, 6}, bits(5, 7), false, 64, true};
// ilp32f and ilp32d: floats come back in fa0
constexpr Sel::Regs Ilp32f{A0, FA0, A0, 30, {A0, A0 + 1}, {5, 6}, bits(5, 7), false, 32, true, 0, A0 + 1};
// soft float: the 8 integer registers alone, and the high half of a long in a1
constexpr Sel::Regs Ilp32{A0, A0, A0, 30, {A0, A0 + 1}, {5, 6}, bits(5, 7), false, 32, true, 0, A0 + 1};

struct R64Sel : Sel {
  const bool rv32;
  R64Sel(Module &mod, Fn &fn, Pool &p) : Sel(mod, fn, p, !mod.opt.rv32 ? &Mr64 : mod.opt.flen ? &Mr32f : &Mr32), rv32(mod.opt.rv32) { rg = !rv32 ? &Lp64d : mod.opt.flen ? &Ilp32f : &Ilp32; }

  static bool i12(int64_t v) { return v >= -2048 && v < 2048; }
  bool num(Ref r, uint8_t k, int64_t *v) const {
    if (!f.isnum(r)) return false;
    *v = k == W || k == S ? (int64_t)(int32_t)f.num(r) : f.num(r);
    return true;
  }
  bool zero(Ref r, uint8_t k) const {
    int64_t v;
    return num(r, k, &v) && v == 0;
  }
  int32_t reg(Ref r, uint8_t k) { return !isfp(k) && zero(r, k) ? 0 : use(r, k); }   // (0: the zero register)
  Ins *only(Ref r) {   // what makes R, when it is read here only
    Ins *d = def(r);
    return d && !need[r] && obj[r] < 0 && f.tmp[r].nuse == 1 && f.tmp[r].blk == cb ? d : nullptr;
  }

  // ---- addresses

  Mem address(Ref r, int size) override {
    Mem a;
    a.on = true;
    Ref b = r;
    int64_t disp = 0;
    for (Ins *d; b > 0 && obj[b] < 0 && (d = def(b)) && d->op == Add && d->cls == (rv32 ? W : L) && f.isnum(d->b) && d->a;) {
      disp += f.num(d->b);
      b = d->a;
    }
    if (b > 0 && obj[b] >= 0) {
      a.slot = obj[b];
      a.disp = disp;
      return a;
    }
    if (b < 0) {
      Con c = f.con[~b];
      c.v += disp;
      if (size && c.sym >= 0 && !c.ext && !c.thread) {   // (auipc and the access)
        a.sym = c.sym;
        a.disp = c.v;
        return a;
      }
      if (c.sym >= 0 && f.con[~b].v == 0 && i12(disp)) {
        a.base = use(b, L);
        a.disp = disp;
      } else
        a.base = use(f.addcon(c), L);
      return a;
    }
    // (size 0: at offsets up to 256 from it)
    if (!i12(disp) || (!size && !i12(disp + 256))) b = r, disp = 0;
    a.base = use(b, L);
    a.disp = disp;
    return a;
  }

  // ---- comparisons

  struct Test { Ref a, b; uint8_t k, cc; };
  // The comparison (of integers) as one that a jump has: with 0 if it can.
  static uint8_t near(uint8_t cc, int64_t *v) {
    if (*v == 1 && (cc == CcL || cc == CcGE)) return *v = 0, cc == CcL ? CcLE : CcG;
    if (*v == -1 && (cc == CcG || cc == CcLE)) return *v = 0, cc == CcG ? CcGE : CcL;
    return cc;
  }
  static uint8_t swap(uint8_t cc) {
    switch (cc) {
      case CcL: return CcG;
      case CcG: return CcL;
      case CcLE: return CcGE;
      case CcGE: return CcLE;
      case CcB: return CcA;
      case CcA: return CcB;
      case CcBE: return CcAE;
      case CcAE: return CcBE;
    }
    return cc;
  }
  void jump(int32_t a, int32_t b, std::vector<MIns> *before = nullptr) {
    MIns o = make(MCmp, L);
    o.a = a;
    o.b = b;
    push(o);
    if (before)
      for (const MIns &x : *before) push(x);
    flush();
  }
  uint8_t condition(Ref r, int32_t) override {   // of the jump at the block's end
    Ins *d = def(r);
    if (!d || d->op != Cmp || !(f.tmp[r].blk == cb || f.tmp[r].nuse == 1)) {
      jump(use(r, W), 0);
      return CcNE;
    }
    if (isfp(d->acls)) {
      uint8_t cc = d->cc;
      bool no = cc == CcNE || cc == CcFNE || cc == CcP;
      if (no) cc = cc == CcP ? CcNP : CcE;
      int32_t t = newv(W);
      jump(t, 0);
      compare(t, d->a, d->b, d->acls, cc);
      return no ? CcE : CcNE;
    }
    Ref a = d->a, b = d->b;
    uint8_t cc = d->cc;
    int64_t v;
    if (num(b, d->acls, &v)) {
      cc = near(cc, &v);
      int32_t x = use(a, d->acls), y = v ? use(f.number(v), L) : 0;
      jump(x, y);
      return cc;
    }
    int32_t x = reg(a, d->acls), y = use(b, d->acls);
    jump(x, y);
    return cc;
  }
  void compare(int32_t to, Ref a, Ref b, uint8_t k, uint8_t cc) {
    MIns o = make(MSet, W, to);
    o.size = k == W || k == S ? 4 : 8;
    o.afp = isfp(k);
    int64_t v;
    if (!o.afp && num(b, k, &v)) {
      cc = near(cc, &v);
      // what slti has: less than a number
      bool fit = v == 0 || (i12(v) && (cc == CcL || cc == CcGE || cc == CcB || cc == CcAE)) || ((cc == CcE || cc == CcNE) && v > -2048 && v <= 2048);
      if (!fit && i12(v + 1) && v != -1 && (cc == CcG || cc == CcLE || cc == CcA || cc == CcBE)) {
        cc = cc == CcG ? CcGE : cc == CcLE ? CcL : cc == CcA ? CcAE : CcB;
        v++;
        fit = true;
      }
      if (fit) {
        o.cc = cc;
        o.hasimm = v != 0;
        o.imm = v;
        o.a = use(a, k);
        return out(o);
      }
      b = f.number(v);
      k = L;
    }
    o.cc = cc;
    o.b = use(b, k);
    o.a = o.afp ? use(a, k) : reg(a, k);
    out(o);
  }
  void select1(MIns &, const Ins &) override { throw Error{"a conditional move"}; }

  // ---- instructions

  void binary(uint8_t op, uint8_t alu, uint8_t cls, int32_t to, int32_t a, int32_t b) {
    MIns o = make(op, cls, to);
    o.alu = alu;
    o.a = a;
    o.b = b;
    out(o);
  }
  void add(const Ins &i) {
    int64_t v;
    Ref a = i.a, b = i.b;
    if (a < 0 && b > 0) std::swap(a, b);
    if (a < 0 && f.con[~a].sym < 0) std::swap(a, b);
    if (num(b, i.cls, &v)) {
      if (a < 0) {
        Con c = f.con[~a];
        c.v += v;
        constant(i.to, c, L);
        return flush();
      }
      if (obj[a] >= 0) {
        MIns o = make(MLea, L, i.to);
        o.mem.on = true;
        o.mem.slot = obj[a];
        o.mem.disp = v;
        return out(o);
      }
      if (v >= -4096 && v <= 4094) {
        MIns o = make(MAdd, i.cls, i.to);
        o.hasimm = true;
        o.imm = v;
        o.a = use(a, i.cls);
        return out(o);
      }
    }
    int32_t y = use(b, i.cls), x = use(a, i.cls);
    binary(MAdd, 0, i.cls, i.to, x, y);
  }
  void field(int32_t to, Ref a, int from, int bits, bool sign) {
    MIns o = make(MBfx, L, to);
    o.imm = from;
    o.size = (uint8_t)bits;
    o.sign = sign;
    o.a = use(a, L);
    out(o);
  }
  void alu(const Ins &i, uint8_t op) {
    Ref a = i.a, b = i.b;
    int64_t v;
    if (isfp(i.cls) || op == AluSub) {
      if (op == AluSub && num(b, i.cls, &v) && v >= -4094 && v <= 4096) {
        MIns o = make(MAdd, i.cls, i.to);
        o.hasimm = true;
        o.imm = -v;
        o.a = use(a, i.cls);
        return out(o);
      }
      int32_t y = use(b, i.cls), x = reg(a, i.cls);
      return binary(MAlu, op, i.cls, i.to, x, y);
    }
    if (a < 0) std::swap(a, b);
    if (num(b, i.cls, &v)) {
      if (i12(v)) {
        MIns o = make(MAlu, i.cls, i.to);
        o.alu = op;
        o.hasimm = true;
        o.imm = v;
        o.a = use(a, i.cls);
        return out(o);
      }
      if (op == AluAnd && v > 0 && !(v & (v + 1))) {
        int w = __builtin_popcountll((uint64_t)v), n = i.cls == L ? 64 : 32;
        if (Ins *d = only(a); d && (d->op == Shr || d->op == Sar) && d->cls == i.cls && f.isnum(d->b) && d->a > 0)
          if (int s = (int)f.num(d->b) & (n - 1); s + w <= n) return field(i.to, d->a, s, w, false);
        return field(i.to, a, 0, w, false);
      }
      if (op == AluAnd && v < 0 && !(-(uint64_t)v & (-(uint64_t)v - 1))) {   // the low bits go
        int s = __builtin_ctzll((uint64_t)v);
        int32_t t = newv(L);
        shift(i.to, t, L, Shl, s);
        return shift(t, a, L, Sar, s);
      }
    }
    int32_t y = use(b, i.cls), x = use(a, i.cls);
    binary(MAlu, op, i.cls, i.to, x, y);
  }
  void multiply(const Ins &i) {
    int64_t v;
    if (isfp(i.cls)) return alu(i, AluFmul);
    Ref a = i.a, b = i.b;
    if (a < 0) std::swap(a, b);
    if (num(b, i.cls, &v) && v > 0 && a > 0) {
      int sh = __builtin_ctzll((uint64_t)v);
      uint64_t odd = (uint64_t)v >> sh;
      bool less = odd > 3 && !(odd & (odd + 1));   // 2^n - 1
      if (odd > 1 && (!((odd - 1) & (odd - 2)) || less)) {
        int32_t t = sh ? newv(i.cls) : i.to, s = newv(i.cls);
        if (sh) shift(i.to, t, i.cls, Shl, sh);
        int32_t x = use(a, i.cls);
        binary(less ? MAlu : MAdd, less ? AluSub : 0, i.cls, t, s, x);
        return shift(s, a, i.cls, Shl, __builtin_ctzll(less ? odd + 1 : odd - 1));
      }
    }
    int32_t y = use(b, i.cls), x = use(a, i.cls);
    binary(MAlu, AluImul, i.cls, i.to, x, y);
  }
  void divide(const Ins &i) {
    if (isfp(i.cls)) {
      if (i.op != Div) throw Error{"a remainder of floats"};
      return alu(i, AluFdiv);
    }
    MIns o = make(MDiv, i.cls, i.to);
    o.sign = i.op == Div || i.op == Rem;
    o.alu = i.op == Rem || i.op == Urem;
    o.b = use(i.b, i.cls);
    o.a = reg(i.a, i.cls);
    out(o);
  }

  void store(const Ins &i, int32_t) override {
    MIns o = make(MStore, i.cls);
    o.size = i.size;
    if (i.cls == X) {
      o.mod = (uint8_t)i.aux;
      o.a = use(i.a, X);
      o.mem = address(i.b, i.size);
      return out(o);
    }
    Ref v = i.a;
    if (!isfp(i.cls)) {
      // the low bytes of an extended value are those of the value
      for (Ins *d = def(v); d && !need[v] && ((d->op == Ext && d->size >= i.size) || (d->op == And && f.isnum(d->b) && i.size < 8 && (~f.num(d->b) & ((1ll << (8 * i.size)) - 1)) == 0)) && d->a > 0; d = def(v)) v = d->a;
    }
    int64_t bits = f.isnum(v) ? f.num(v) : 1;
    if (i.size < 8) bits &= (1ll << (8 * i.size)) - 1;
    if (bits == 0 && !(rv32 && i.size == 8)) o.fp = false, o.hasimm = true;   // (rv32 has no store of 8 bytes of x0)
    else if (i.cls == S && f.isnum(v)) o.fp = false, o.a = use(f.number((int32_t)bits), W);
    else o.a = use(v, i.cls);
    o.mem = address(i.b, i.size);
    out(o);
  }
  bool immstore(int64_t v) const override { return v == 0; }

  // (no access that overlaps another: they may not be aligned)
  void copy(const Mem &d, const Mem &s, uint32_t n, std::vector<MIns> &to, bool) override {
    std::vector<std::pair<uint32_t, uint8_t>> parts;
    for (uint32_t o = 0; o < n;) {
      uint8_t z = n - o >= 8 && !rv32 ? 8 : n - o >= 4 ? 4 : n - o >= 2 ? 2 : 1;
      if (rv32 && z > aligned) z = (uint8_t)aligned;   // (a core need not do unaligned accesses)
      parts.emplace_back(o, z);
      o += z;
    }
    for (size_t k = (parts.size() + 1) / 2 * 2; k > 0; k -= 2) {
      int32_t v[2] = {0, 0};
      for (size_t q : {k - 1, k - 2}) {
        if (q >= parts.size()) continue;
        MIns st = make(MStore, L);
        st.size = parts[q].second;
        st.a = v[q & 1] = newv(L);
        st.mem = d;
        st.mem.disp += parts[q].first;
        to.push_back(st);
      }
      for (size_t q : {k - 1, k - 2}) {
        if (q >= parts.size()) continue;
        MIns ld = make(MLoad, L, v[q & 1]);
        ld.size = parts[q].second;
        ld.sign = ld.size == 4;
        ld.mem = s;
        ld.mem.disp += parts[q].first;
        to.push_back(ld);
      }
    }
  }

  // The lp64d ABI: 8 registers of each kind. A float goes in a general register when those of floats are taken, or it is variadic; an
  // aggregate of one or two numbers, a float among them, in a register for each; another one of up to 16 bytes in general registers, of
  // which the last one may be on the stack instead; a larger one is a copy of the caller's.
  static int floats(const Type &t) {   // the numbers of such an aggregate, or 0
    if (t.dark || t.uni || t.leaves.empty() || t.leaves.size() > 2) return 0;
    for (const Type::Leaf &l : t.leaves)
      if (l.fp) return (int)t.leaves.size();
    return 0;
  }
  bool inmem(const Type &t) const override { return t.dark || (t.size > (rv32 ? 8u : 16u) && !(rv32 && rv32_floats(t, m.opt.flen))) || !t.size; }
  static void numbers(Place &p, const Type &t, int ni, int ns) {
    for (const Type::Leaf &l : t.leaves)
      if (l.fp) p.add(FA0 + ns++, l.size == 8 ? D : S, l.off, l.size);
      else p.add(A0 + ni++, l.size == 8 ? L : W, l.off, l.size);
  }
  // ILP32: words in a0 to a7 and then on the stack. A long is two of them, which only a variadic one must have in an even register;
  // on the stack it is on 8 bytes. An aggregate of up to 8 bytes is like that, a larger one a copy of the caller's.
  std::vector<Place> words(const ArgTypes &args, bool hidden, Taken *tk) {
    int ni = hidden, ns = 0;
    uint32_t off = 0;
    std::vector<Place> out;
    for (size_t k = 0; k < args.size(); k++) {
      auto &a = args[k];
      const bool var = (int32_t)k >= named;
      Place p;
      const Type *t = a.second >= 0 ? &m.types[a.second] : nullptr;
      if (!t && isfp(a.first)) {   // (soften has made words of those that go elsewhere)
        if (ns >= 8 || var) throw Error{"a float without a register"};
        p.add(FA0 + ns++, a.first, 0, a.first == D ? 8 : 4);
        out.push_back(p);
        continue;
      }
      if (int n = t && !var ? rv32_floats(*t, m.opt.flen) : 0) {
        int nf = 0;
        for (const Type::Leaf &l : t->leaves) nf += l.fp;
        if (ns + nf <= 8 && ni + n - nf <= 8) {
          numbers(p, *t, ni, ns);
          ns += nf, ni += n - nf;
          out.push_back(p);
          continue;
        }
      }
      if (t && (t->dark || t->size > 8 || !t->size)) p.ptr = true, t = nullptr;
      const uint32_t size = t ? t->size : 4;
      const bool wide = t ? t->align >= 8 : a.pair && !p.ptr;
      if (var && wide) ni += ni & 1;
      for (uint32_t at = 0; at < size; at += 4) {
        const uint32_t n = std::min(size - at, 4u);
        if (ni < 8) p.add(A0 + ni++, L, at, n);
        else {
          if (!at && wide) off = (off + 7) & ~7u;
          if (!at) p.off = (int32_t)off, p.rest = 0;
          else if (p.n) p.off = (int32_t)off, p.rest = at;
          off += 4;
        }
      }
      out.push_back(p);
    }
    *tk = {std::min(ni, 8), ns, off};
    return out;
  }
  std::vector<Place> places(const ArgTypes &args, bool hidden, Taken *tk) override {
    if (rv32) return words(args, hidden, tk);
    int ni = hidden, ns = 0;
    uint32_t off = 0;
    std::vector<Place> out;
    auto stack = [&](uint32_t al) {
      off = (off + al - 1) & ~(al - 1);
      off += 8;
      return (int32_t)off - 8;
    };
    for (size_t k = 0; k < args.size(); k++) {
      auto &a = args[k];
      bool var = (int32_t)k >= named;
      Place p;
      const Type *t = a.second >= 0 ? &m.types[a.second] : nullptr;
      if (t && inmem(*t)) p.ptr = true, t = nullptr;
      if (!t) {
        uint8_t c = p.ptr ? (uint8_t)L : a.first;
        if (isfp(c) && !var && ns < 8) p.add(FA0 + ns++, c, 0, 8);
        else if (ni < 8) p.add(A0 + ni++, c, 0, 8);
        else p.off = stack(8);
        out.push_back(p);
        continue;
      }
      if (int n = var ? 0 : floats(*t)) {
        int nf = 0;
        for (const Type::Leaf &l : t->leaves) nf += l.fp;
        if (ns + nf <= 8 && ni + n - nf <= 8) {
          numbers(p, *t, ni, ns);
          ns += nf, ni += n - nf;
          out.push_back(p);
          continue;
        }
      }
      bool two = t->size > 8;
      if (var && t->align >= 16) ni += ni & 1;
      if (ni >= 8) {
        p.off = stack(t->align >= 16 ? 16 : 8);
        if (two) stack(8);
      } else {
        p.add(A0 + ni++, L, 0, std::min(t->size, 8u));
        if (two && ni < 8) p.add(A0 + ni++, L, 8, t->size - 8);
        else if (two) p.off = stack(8), p.add(NoReg, L, 8, t->size - 8);
      }
      out.push_back(p);
    }
    *tk = {ni, ns, off};
    return out;
  }
  Place result(const Type &t) override {
    Place p;
    if (rv32) {
      if (rv32_floats(t, m.opt.flen)) return numbers(p, t, 0, 0), p;
      for (uint32_t k = 0; k < t.size; k += 4) p.add(A0 + (int)k / 4, L, k, std::min(t.size - k, 4u));
      return p;
    }
    if (floats(t)) return numbers(p, t, 0, 0), p;
    for (uint32_t k = 0; k < t.size; k += 8) p.add(A0 + (int)k / 8, L, k, std::min(t.size - k, 8u));
    return p;
  }

  void operation(const Ins &i, int32_t p) override {
    switch (i.op) {
      case Vastart: {
        MIns st = make(MStore, L), la = make(MLea, L, newv(L));
        st.size = word;
        st.a = la.d;
        st.mem = address(i.a, word);
        la.mem.on = true;
        la.mem.slot = mf.vaint < 8 ? mf.vaobj : over;
        la.mem.disp = mf.vaint < 8 ? word * mf.vaint : 0;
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
      case Div: case Rem: case Udiv: case Urem: return divide(i);
      case Neg: return binary(MUn, 0, i.cls, i.to, use(i.a, i.cls), 0);
      case Shl: case Shr: case Sar: {
        if (f.isnum(i.b)) {
          int s = (int)f.num(i.b) & (i.cls == L ? 63 : 31);
          if (Ins *d = i.op == Shl && i.cls == L && s < 32 ? only(i.a) : nullptr; d && d->op == Ext && d->size == 4 && !d->sign && d->a > 0) {
            int32_t t = newv(L);   // (one shift for both)
            shift(i.to, t, L, Shr, 32 - s);
            return shift(t, d->a, L, Shl, 32);
          }
          return shift(i.to, i.a, i.cls, i.op, s);
        }
        int32_t y = use(i.b, W), x = reg(i.a, i.cls);
        return binary(MShift, i.op, i.cls, i.to, x, y);
      }
      case Mulh: {
        if (i.cls != L && !rv32) throw Error{"the high half of a product of words"};
        MIns o = make(MMulh, L, i.to);
        o.sign = i.sign;
        o.b = use(i.b, L);
        o.a = use(i.a, L);
        return out(o);
      }
      case Cmp: return compare(i.to, i.a, i.b, i.acls, i.cc);
      case Xadd: case Cmpxchg1: return atomic(i);
      case Load: case Vload: return load(i.to, i.cls, i, i.sign);
      case Ext:
        if (Ins *l = loaded(i.a, p); l && l->size == i.size && !isfp(l->cls)) return load(i.to, i.cls, *l, i.sign || (i.size == 4 && i.cls == W));
        return extend(i.to, i.a, i.cls, i.size, i.sign);
      case Exts: case Truncd: case Ftosi: case Ftoui: case Sitof: case Uitof: {
        MIns o = make(MCvt, i.cls, i.to);
        o.afp = isfp(i.acls);
        o.size = i.acls == L || i.acls == D ? 8 : 4;
        o.sign = i.op == Ftosi || i.op == Sitof;
        o.a = o.afp ? use(i.a, i.acls) : reg(i.a, i.acls);
        return out(o);
      }
      case Vec: {
        MIns o = make(MVec, i.cls, i.to);
        o.cc = i.cc;
        o.size = i.acls;
        o.mod = i.size;
        o.imm = i.aux;
        if (i.cc == VConst) {
          o.imm = f.num(i.a);
          if (int64_t hi = f.num(i.b); hi != o.imm) {
            o.op = MLoad;
            o.size = 16;
            o.mod = 0;
            o.mem.on = true;
            o.mem.fcon = pool.get(o.imm, 16, hi);
          }
          return out(o);
        }
        if (i.b) o.b = use(i.b, X);
        o.a = use(i.a, i.cc == VBcast ? i.acls : (uint8_t)X);
        return out(o);
      }
      case Maskload: case Maskstore: {   // (without a mask: the elements are twice their size apart)
        const bool to = i.op == Maskstore;
        const Ref mask = to ? i.aux : i.b;
        MIns o = make(MVec, X, i.to);
        o.cc = to ? VMaskstore : VMaskload;
        o.size = i.size;
        o.mod = i.acls;
        o.sign = !mask;
        const int32_t m = mask ? use(mask, X) : use(f.number(2 * i.size), L);
        if (to) o.a = use(i.a, X), o.b = m;
        else o.a = m;
        o.mem = address(to ? i.b : i.a, 16);
        return out(o);
      }
      case Cast: {
        MIns o = make(isfp(i.cls) == isfp(i.acls) ? MMov : MFmov, i.cls, i.to);
        o.afp = isfp(i.acls);
        o.a = use(i.a, i.acls);
        return out(o);
      }
    }
    throw Error{"an operation without a selection (" + std::to_string(i.op) + ")"};
  }
  void load(int32_t to, uint8_t cls, const Ins &l, bool sign) {
    MIns o = make(MLoad, cls, to);
    o.size = l.size;
    o.sign = sign || cls == W;
    if (l.size < 4) o.sign = sign;
    if (cls == X) o.mod = (uint8_t)l.aux;
    o.mem = address(l.a, l.size);
    out(o);
  }
};

}  // namespace

std::unique_ptr<Sel> r64_sel(Module &m, Fn &f, Pool &pool) { return std::make_unique<R64Sel>(m, f, pool); }

}  // namespace cg
