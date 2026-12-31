// The instruction selection for arm64 (the walk is isel.h's). Its instructions have three operands and reach memory by loads and stores
// only; what folds into them is a shift or an extension of the second operand, a multiplication into a sum, and the parts of an address.
#include "a64.h"
#include "isel.h"

namespace cg {

namespace a64 {

bool logimm(uint64_t x, bool wide) {   // a run of ones, rotated, repeated (as QBE tells it)
  if (!wide) x = (x & 0xffffffff) | x << 32;
  if (x & 1) x = ~x;
  if (x == 0) return false;
  if (x == 0xaaaaaaaaaaaaaaaa) return true;
  uint64_t n = x;
  if (0x1111111111111111 * (x & 0xf) == x) n = x & 0xf;
  else if (0x0101010101010101 * (x & 0xff) == x) n = x & 0xff;
  else if (0x0001000100010001 * (x & 0xffff) == x) n = x & 0xffff;
  else if (0x0000000100000001 * (x & 0xffffffff) == x) n = x & 0xffffffff;
  return (n & (n + (n & -n))) == 0;
}

}  // namespace a64

namespace {

using namespace a64;

constexpr Sel::Regs Aapcs{0, V0, 8, 9, {0, 1}, {9, 10}, bit(9) | bit(10) | bit(11), false, 192, false};
// (Apple's: the variadic arguments are on the stack)
constexpr Sel::Regs Apple{0, V0, 8, 9, {0, 1}, {9, 10}, bit(9) | bit(10) | bit(11), false, 0, false};

// The machine's condition after a comparison (invert() holds for these as well; an unordered one sets C and V).
uint8_t code(uint8_t cc, bool fp) {
  switch (cc) {
    case CcE: case CcFE: return Eq;
    case CcNE: case CcFNE: return Ne;
    case CcB: return fp ? Mi : Lo;
    case CcBE: return Ls;
    case CcA: return fp ? Gt : Hi;
    case CcAE: return fp ? Ge : Hs;
    case CcL: return Lt;
    case CcLE: return Le;
    case CcG: return Gt;
    case CcGE: return Ge;
    case CcP: return Vs;
    case CcNP: return Vc;
    case CcS: return Mi;
    case CcNS: return Pl;
  }
  throw Error{"a condition"};
}

struct A64Sel : Sel {
  A64Sel(Module &mod, Fn &fn, Pool &p) : Sel(mod, fn, p, &Ma64) { rg = mod.opt.apple ? &Apple : &Aapcs; }

  bool num(Ref r, uint8_t k, int64_t *v) const {
    if (!f.isnum(r)) return false;
    *v = k == W || k == S ? (int64_t)(int32_t)f.num(r) : f.num(r);
    return true;
  }
  bool zero(Ref r, uint8_t k) const {
    int64_t v;
    return num(r, k, &v) && v == 0;
  }
  bool fpimm(int64_t v, uint8_t k) const override { return a64::fpimm(v, k == D); }

  // ---- addresses

  static bool reach(int64_t d, int size) {
    if (!size) return d >= 0 && d < 4096 && d % 8 == 0;
    return (d >= -256 && d < 256) || (d >= 0 && d % size == 0 && d / size < 4096);
  }
  Mem address(Ref r, int size) override {
    Mem a;
    a.on = true;
    Ref b = r;
    int64_t disp = 0;
    for (Ins *d; b > 0 && obj[b] < 0 && (d = def(b)) && d->op == Add && d->cls == L && f.isnum(d->b) && d->a;) {
      disp += f.num(d->b);
      b = d->a;
    }
    if (b > 0 && obj[b] >= 0) {
      a.slot = obj[b];
      a.disp = disp;
      return a;
    }
    if (b < 0) {
      if (f.con[~b].sym >= 0 && f.con[~b].v == 0 && reach(disp, size)) {
        a.base = use(b, L);
        a.disp = disp;
      } else {
        Con c = f.con[~b];
        c.v += disp;
        a.base = use(f.addcon(c), L);
      }
      return a;
    }
    if (disp) {
      if (!reach(disp, size)) b = r, disp = 0;
      a.base = use(b, L);
      a.disp = disp;
      return a;
    }
    Ins *d = size ? def(b) : nullptr;
    if (!d || d->op != Add || d->cls != L || d->a < 0 || d->b < 0 || !foldable(b, d)) {
      a.base = use(b, L);
      return a;
    }
    for (int k = 0; k < 2; k++) {
      Ref x = k ? d->b : d->a, y = k ? d->a : d->b;
      Mem t = a;
      if (index(y, size, t)) {
        t.base = use(x, L);
        need[t.index] = 1;
        return t;
      }
    }
    a.base = use(d->a, L);
    a.index = use(d->b, L);
    return a;
  }
  // y as an index: a word extended, or a value times the size
  bool index(Ref y, int size, Mem &t) {
    Ins *e = obj[y] < 0 ? def(y) : nullptr;
    if (!e) return false;
    if (e->op == Shl && e->cls == L && f.isnum(e->b) && f.num(e->b) > 0 && f.num(e->b) < 5 && (1 << f.num(e->b)) == size && foldable(y, e) && e->a > 0) {
      t.scale = (uint8_t)size;
      t.index = e->a;
      if (Ins *x = def(e->a); x && word(e->a, x)) t.index = x->a, t.ext = x->sign ? ModSxtw : ModUxtw;
      return true;
    }
    if (!word(y, e)) return false;
    t.index = e->a;
    t.ext = e->sign ? ModSxtw : ModUxtw;
    return true;
  }
  bool word(Ref r, const Ins *d) { return d->op == Ext && d->size == 4 && d->cls == L && d->a > 0 && foldable(r, d); }

  // ---- operands

  // The second operand of o, with a shift (or, for sums, an extension) of it taken in.
  void second(MIns &o, Ref r, uint8_t k, bool sum) {
    if (Ins *d = def(r); d && !need[r] && obj[r] < 0 && f.tmp[r].blk == cb && d->cls == k) {
      bool one = f.tmp[r].nuse == 1;
      int n = k == L ? 63 : 31;
      if ((d->op == Shl || d->op == Shr || d->op == Sar) && f.isnum(d->b) && d->a > 0) {
        int64_t s = f.num(d->b) & n;
        if (one || (d->op == Shl && s <= 4)) {
          o.imm = s;
          o.mod = d->op == Shl ? ModLsl : d->op == Shr ? ModLsr : ModAsr;
          if (Ins *x = def(d->a); sum && o.mod == ModLsl && s <= 4 && x && k == L && word(d->a, x)) {
            o.mod = x->sign ? ModSxtw : ModUxtw;
            o.b = use(x->a, W);
          } else
            o.b = use(d->a, k);
          return;
        }
      } else if (sum && k == L && word(r, d)) {
        o.mod = d->sign ? ModSxtw : ModUxtw;
        o.b = use(d->a, W);
        return;
      }
    }
    o.b = use(r, k);
  }
  static bool sumimm(int64_t v) {
    uint64_t u = v < 0 ? 0 - (uint64_t)v : (uint64_t)v;
    return u < 4096 || (u < (1 << 24) && !(u & 4095));
  }

  uint8_t condition(Ref r, int32_t p) override {
    Ins *d = def(r);
    if (d && d->op == Cmp && (f.tmp[r].blk == cb || f.tmp[r].nuse == 1)) return compare(*d, p);
    MIns o = make(MCmp, W);
    o.hasimm = true;
    o.a = use(r, W);
    out(o);
    return Ne;
  }
  uint8_t compare(const Ins &c, int32_t) {
    uint8_t cc = c.cc, k = c.acls;
    Ref a = c.a, b = c.b;
    int64_t v;
    if (isfp(k)) {
      MIns i = make(MCmp, k);
      i.sign = cc != CcE && cc != CcNE && cc != CcFE && cc != CcFNE;   // (a NaN is then an exception)
      if (zero(b, k)) i.hasimm = true;
      else i.b = use(b, k);
      i.a = use(a, k);
      out(i);
      return code(cc, true);
    }
    bool eq = cc == CcE || cc == CcNE;
    if (num(b, k, &v)) {
      if (v == 0 && eq)
        if (Ins *d = def(a); d && d->op == And && d->cls == k && !need[a] && f.tmp[a].blk == cb && f.tmp[a].nuse <= 2) {
          MIns i = make(MTest, k);
          int64_t w;
          if (num(d->b, k, &w) && logimm((uint64_t)w, k == L)) i.hasimm = true, i.imm = w;
          else second(i, d->b, k, false);
          i.a = use(d->a, k);
          out(i);
          return code(cc, false);
        }
      if (sumimm(v)) {
        MIns i = make(MCmp, k);
        i.hasimm = true;
        i.imm = v;
        i.a = use(a, k);
        out(i);
        return code(cc, false);
      }
    }
    MIns i = make(MCmp, k);
    second(i, b, k, true);
    i.a = use(a, k);
    out(i);
    return code(cc, false);
  }
  void select1(MIns &o, const Ins &i) override {   // (no register: zero)
    if (isfp(i.cls) || !zero(i.b, i.cls)) o.a = use(i.b, i.cls);
    if (isfp(i.cls) || !zero(i.a, i.cls)) o.b = use(i.a, i.cls);
  }

  // ---- instructions

  Ins *factor(Ref r, uint8_t k) {   // a product that is read here only
    Ins *d = def(r);
    return d && d->op == Mul && d->cls == k && !isfp(k) && f.tmp[r].nuse == 1 && f.tmp[r].blk == cb && !need[r] ? d : nullptr;
  }
  void madd(const Ins &i, Ref a, const Ins *m, bool sub) {
    MIns o = make(MMadd, i.cls, i.to);
    o.alu = sub;
    o.a = use(m->a, i.cls);
    o.b = use(m->b, i.cls);
    o.mem.base = use(a, i.cls);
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
      if (sumimm(v) || (v < (1 << 24) && v > -(1 << 24))) {
        MIns o = make(MAdd, i.cls, i.to);
        o.hasimm = true;
        o.imm = v;
        o.a = use(a, i.cls);
        return out(o);
      }
    }
    if (Ins *d = factor(b, i.cls)) return madd(i, a, d, false);
    if (Ins *d = factor(a, i.cls)) return madd(i, b, d, false);
    MIns o = make(MAdd, i.cls, i.to);
    second(o, b, i.cls, true);
    if (o.mod == ModNone && a > 0) {   // (the other one may have a shift)
      MIns q = o;
      q.b = 0;
      second(q, a, i.cls, true);
      if (q.mod != ModNone) {
        q.a = o.b;
        return out(q);
      }
    }
    o.a = use(a, i.cls);
    out(o);
  }
  void alu(const Ins &i, uint8_t op) {
    MIns o = make(MAlu, i.cls, i.to);
    o.alu = op;
    o.comm = op != AluSub && op != AluFsub && op != AluFdiv;
    Ref a = i.a, b = i.b;
    if (isfp(i.cls)) {
      o.b = use(b, i.cls);
      o.a = use(a, i.cls);
      return out(o);
    }
    int64_t v;
    if (op == AluSub) {
      if (num(b, i.cls, &v) && v > -(1 << 24) && v < (1 << 24)) {
        o.op = MAdd;
        o.hasimm = true;
        o.imm = -v;
        o.a = use(a, i.cls);
        return out(o);
      }
      if (Ins *d = factor(b, i.cls)) return madd(i, a, d, true);
      second(o, b, i.cls, true);
      if (!zero(a, i.cls)) o.a = use(a, i.cls);
      else if (o.mod >= ModUxtw) o.a = use(a, i.cls);   // (31 is sp there)
      return out(o);
    }
    if (a < 0) std::swap(a, b);
    bool l = i.cls == L;
    if (num(b, i.cls, &v)) {
      if (op == AluXor && v == -1) {   // mvn
        o.alu = AluOr;
        o.inv = true;
        second(o, a, i.cls, false);
        return out(o);
      }
      if (op == AluAnd && v > 0 && !(v & (v + 1)))
        if (Ins *d = def(a); d && (d->op == Shr || d->op == Sar) && d->cls == i.cls && f.isnum(d->b) && !need[a] && f.tmp[a].nuse == 1 && f.tmp[a].blk == cb) {
          int n = l ? 64 : 32, s = (int)f.num(d->b) & (n - 1), w = __builtin_popcountll((uint64_t)v);
          if (s + w <= n) return field(i.to, d->a, i.cls, s, w, false);
        }
      if (op == AluAnd && l && v == 0xffffffffll) return extend(i.to, a, L, 4, false);
      if (logimm((uint64_t)v, l)) {
        o.hasimm = true;
        o.imm = v;
        o.a = use(a, i.cls);
        return out(o);
      }
    }
    // the one that is an inverted value, or a shifted one, goes second
    auto inverted = [&](Ref r) -> Ins * {
      Ins *d = def(r);
      int64_t w = 0;
      return d && d->op == Xor && d->cls == i.cls && num(d->b, i.cls, &w) && w == -1 && !need[r] && f.tmp[r].nuse == 1 && f.tmp[r].blk == cb ? d : nullptr;
    };
    if (!inverted(b) && a > 0 && inverted(a)) std::swap(a, b);
    if (Ins *d = inverted(b)) o.inv = true, second(o, d->a, i.cls, false);
    else {
      second(o, b, i.cls, false);
      if (o.mod == ModNone && a > 0) {
        MIns q = o;
        q.b = 0;
        second(q, a, i.cls, false);
        if (q.mod != ModNone) {
          q.a = o.b;
          return out(q);
        }
      }
    }
    o.a = use(a, i.cls);
    out(o);
  }
  void field(int32_t to, Ref a, uint8_t cls, int from, int bits, bool sign) {
    MIns o = make(MBfx, cls, to);
    o.imm = from;
    o.size = (uint8_t)bits;
    o.sign = sign;
    o.a = use(a, cls);
    out(o);
  }
  void multiply(const Ins &i) {
    int64_t v;
    if (isfp(i.cls)) return alu(i, AluFmul);
    Ref a = i.a, b = i.b;
    if (a < 0) std::swap(a, b);
    if (num(b, i.cls, &v) && v > 0 && a > 0) {
      int sh = __builtin_ctzll((uint64_t)v);
      uint64_t odd = (uint64_t)v >> sh;
      bool less = !(odd & (odd + 1));   // 2^n - 1
      if (odd > 1 && (!((odd - 1) & (odd - 2)) || (less && !sh))) {
        int32_t t = sh ? newv(i.cls) : i.to;
        if (sh) shift(i.to, t, i.cls, Shl, sh);
        int n = __builtin_ctzll(less && odd != 3 ? odd + 1 : odd - 1);
        if (less && odd != 3) {
          int32_t s = newv(i.cls);
          MIns o = make(MAlu, i.cls, t);
          o.alu = AluSub;
          o.a = s;
          o.b = use(a, i.cls);
          out(o);
          return shift(s, a, i.cls, Shl, n);
        }
        MIns o = make(MAdd, i.cls, t);
        o.mod = ModLsl;
        o.imm = n;
        o.a = o.b = use(a, i.cls);
        return out(o);
      }
    }
    MIns o = make(MAlu, i.cls, i.to);
    o.alu = AluImul;
    o.comm = true;
    if (Ins *x = def(a), *y = def(b); i.cls == L && x && y && !need[a] && !need[b] && x->sign == y->sign && word(a, x) && word(b, y)) {
      o.mod = x->sign ? ModSxtw : ModUxtw;   // smull, umull
      o.b = use(y->a, W);
      o.a = use(x->a, W);
      return out(o);
    }
    o.b = use(b, i.cls);
    o.a = use(a, i.cls);
    out(o);
  }
  void divide(const Ins &i) {
    if (isfp(i.cls)) {
      if (i.op != Div) throw Error{"a remainder of floats"};
      return alu(i, AluFdiv);
    }
    bool rem = i.op == Rem || i.op == Urem;
    MIns o = make(MDiv, i.cls, i.to);
    o.sign = i.op == Div || i.op == Rem;
    if (rem) {
      MIns s = make(MMadd, i.cls, i.to);
      s.alu = 1;
      o.d = s.a = newv(i.cls);
      s.b = use(i.b, i.cls);
      s.mem.base = use(i.a, i.cls);
      o.a = s.mem.base;
      o.b = s.b;
      push(s);
      return out(o);
    }
    o.b = use(i.b, i.cls);
    o.a = use(i.a, i.cls);
    out(o);
  }

  void store(const Ins &i, int32_t) override {
    MIns o = make(MStore, i.cls);
    o.size = i.size;
    if (i.cls == X) {   // (the register's first SIZE bytes)
      o.a = use(i.a, X);
      o.mem = address(i.b, i.size);
      return out(o);
    }
    Ref v = i.a;
    if (!isfp(i.cls)) {
      // the low bytes of an extended value are those of the value
      for (Ins *d = def(v); d && !need[v] && ((d->op == Ext && d->size >= i.size) || (d->op == And && f.isnum(d->b) && i.size < 8 && (~f.num(d->b) & ((1ll << (8 * i.size)) - 1)) == 0)) && d->a > 0; d = def(v)) v = d->a;
    }
    if (f.isnum(v) && i.size <= 8 && (i.size == 8 ? f.num(v) : f.num(v) & ((1ll << (8 * i.size)) - 1)) == 0) o.fp = false, o.hasimm = true;
    else o.a = use(v, i.cls);
    o.mem = address(i.b, i.size);
    out(o);
  }
  bool immstore(int64_t v) const override { return v == 0; }

  // Two loads and two stores at a time, which the emitter makes pairs of; what is left at the end overlaps what is before it.
  void copy(const Mem &d, const Mem &s, uint32_t n, std::vector<MIns> &to, bool) override {
    struct Piece { uint32_t off; uint8_t size; };
    std::vector<Piece> parts;
    uint32_t o = 0;
    uint8_t big = fits(16) ? 16 : 8;
    while (n - o >= big) parts.push_back({o, big}), o += big;
    while (o < n) {
      uint32_t left = n - o;
      uint8_t z = left > 8 && n >= 16 && big == 16 ? 16 : left >= 8 ? 8 : left > 4 && n >= 8 ? 8 : left >= 4 ? 4 : left > 2 && n >= 4 ? 4 : left >= 2 ? 2 : 1;
      uint32_t at = std::min(o, n - z);
      parts.push_back({at, z});
      o = at + z;
    }
    for (size_t k = (parts.size() + 1) / 2 * 2; k > 0; k -= 2) {
      int32_t v[2] = {0, 0};
      for (size_t q : {k - 1, k - 2}) {
        if (q >= parts.size()) continue;
        uint8_t c = parts[q].size == 16 ? X : parts[q].size == 8 ? L : W;
        MIns st = make(MStore, c);
        st.size = parts[q].size;
        st.a = v[q & 1] = newv(c);
        st.mem = d;
        st.mem.disp += parts[q].off;
        to.push_back(st);
      }
      for (size_t q : {k - 1, k - 2}) {
        if (q >= parts.size()) continue;
        MIns ld = make(MLoad, mf.cls[v[q & 1]], v[q & 1]);
        ld.size = parts[q].size;
        ld.mem = s;
        ld.mem.disp += parts[q].off;
        to.push_back(ld);
      }
    }
  }

  // AAPCS64: 8 registers of each kind. An aggregate of up to four floats of one size has each in one; another of up to 16 bytes is in one or
  // two; a larger one is a copy of the caller's. Apple's has what is on the stack at its own size and alignment, and all variadic
  // arguments there, in 8 bytes or a multiple; an aggregate's first register may be an odd one.
  static int floats(const Type &t) {
    if (t.dark || t.leaves.empty()) return 0;
    uint32_t z = t.leaves[0].size, end = 0;
    for (const Type::Leaf &l : t.leaves) {
      if (!l.fp || l.size != z || l.off % z) return 0;
      end = std::max(end, l.off + z);
    }
    return end <= 4 * z && end == t.size ? (int)(end / z) : 0;
  }
  bool inmem(const Type &t) const override { return !floats(t) && (t.dark || t.size > 16); }
  std::vector<Place> places(const ArgTypes &args, bool, Taken *tk) override {
    int ni = 0, ns = 0;
    uint32_t off = 0;
    bool apple = m.opt.apple;
    std::vector<Place> out;
    auto stack = [&](uint32_t size, uint32_t al) {
      off = (off + al - 1) & ~(al - 1);
      uint32_t at = off;
      off += apple ? size : (size + 7) & ~7u;
      return (int32_t)at;
    };
    for (auto &a : args) {
      if (apple && (int32_t)out.size() == named) ni = ns = 8, off = (off + 7) & ~7u;
      bool va = apple && (int32_t)out.size() >= named;
      Place p;
      const Type *t = a.second >= 0 ? &m.types[a.second] : nullptr;
      int n = t ? floats(*t) : 0;
      if (t && !n && inmem(*t)) p.ptr = true, t = nullptr;
      if (!t) {
        if (apple && !va && !p.ptr && (a.first == W || a.first == S)) p.size = (uint8_t)(a.narrow ? std::abs(a.narrow) : 4);
        if (!p.ptr && isfp(a.first)) {
          if (ns < 8) p.add(V0 + ns++, a.first, 0, 8);
          else p.off = stack(p.size, p.size);
        } else if (ni < 8) p.add(ni++, p.ptr ? (uint8_t)L : a.first, 0, 8);
        else p.off = stack(p.size, p.size);
      } else if (n) {
        if (ns + n <= 8) fill(p, *t, n, ns), ns += n;
        else ns = 8, p.off = stack(t->size, apple && !va ? t->leaves[0].size : t->align < 16 ? 8 : 16);
      } else {
        n = (int)(t->size + 7) / 8;
        if (t->align >= 16 && !apple) ni += ni & 1;
        if (ni + n <= 8) fill(p, *t, 0, ni), ni += n;
        else ni = 8, p.off = stack(whole(t->size), t->align < 16 ? 8 : 16);
      }
      if (va) off = (off + 7) & ~7u;
      out.push_back(p);
    }
    *tk = {ni, ns, off};
    return out;
  }
  static void fill(Place &p, const Type &t, int fp, int from) {
    uint32_t z = fp ? t.leaves[0].size : 8;
    for (uint32_t k = 0; k < (fp ? (uint32_t)fp : (t.size + 7) / 8); k++)
      p.add((fp ? V0 : 0) + from + (int)k, fp ? (z == 8 ? D : S) : L, z * k, fp ? z : std::min(t.size - 8 * k, 8u));
  }
  Place result(const Type &t) override {
    Place p;
    fill(p, t, floats(t), 0);
    return p;
  }

  void operation(const Ins &i, int32_t p) override {
    switch (i.op) {
      case Vastart: {   // the stack's, the ends of the two save areas, and how far before them the next ones are
        Mem a = address(i.a, 0);
        std::vector<MIns> made;
        made.swap(pend);
        if (m.opt.apple) {   // (one address)
          MIns st = make(MStore, L), la = make(MLea, L, st.a = newv(L));
          st.size = 8;
          st.mem = a;
          la.mem.on = true;
          la.mem.slot = over;
          push(st);
          push(la);
          pend.swap(made);
          return flush();
        }
        auto put = [&](uint8_t size, int32_t at) {
          MIns st = make(MStore, size == 8 ? L : W);
          st.size = size;
          st.mem = a;
          st.mem.disp += at;
          return st;
        };
        for (int k = 0; k < 3; k++) {
          MIns st = put(8, 8 * k), la = make(MLea, L, st.a = newv(L));
          la.mem.on = true;
          la.mem.slot = k ? mf.vaobj : over;
          la.mem.disp = k == 2 ? 192 : k ? 64 : 0;
          push(st);
          push(la);
        }
        for (int k = 0; k < 2; k++) {
          MIns st = put(4, 24 + 4 * k), im = make(MImm, W, st.a = newv(W));
          im.imm = k ? (mf.vafp - 8) * 16 : (mf.vaint - 8) * 8;
          push(st);
          push(im);
        }
        pend.swap(made);
        return flush();
      }
      case Tlv: {   // the function that the variable's descriptor starts with, called with the descriptor's address
        MIns o = make(MCall, L, i.to), fn = make(MLoad, L, newv(L)), at = make(MTls, L, newv(L));
        o.fd = rg->ret;
        o.call = (int32_t)mf.calls.size();
        o.clob = mf.mc->clobber();
        at.mem.on = at.mem.thread = true;
        at.mem.sym = i.aux;
        fn.size = 8;
        fn.mem.on = true;
        fn.mem.base = at.d;
        MCallInfo ci;
        ci.eh = EhNever;
        ci.uses = {{at.d, (int8_t)0}, {fn.d, mf.mc->itmp}};
        mf.calls.push_back(std::move(ci));
        mf.hascall = true;
        push(o);
        push(fn);
        return push(at);
      }
      case Add: return isfp(i.cls) ? alu(i, AluFadd) : add(i);
      case Sub: return alu(i, isfp(i.cls) ? AluFsub : AluSub);
      case And: return alu(i, AluAnd);
      case Or: return alu(i, AluOr);
      case Xor: return alu(i, AluXor);
      case Mul: return multiply(i);
      case Div: case Rem: case Udiv: case Urem: return divide(i);
      case Neg: {
        MIns o = make(MUn, i.cls, i.to);
        o.a = use(i.a, i.cls);
        return out(o);
      }
      case Shl: case Shr: case Sar: {
        int n = i.cls == L ? 64 : 32;
        if (f.isnum(i.b)) {
          int s = (int)f.num(i.b) & (n - 1);
          if (Ins *d = i.op != Shl ? def(i.a) : nullptr; d && d->op == Shl && d->cls == i.cls && f.isnum(d->b) && !need[i.a] && f.tmp[i.a].nuse == 1 && f.tmp[i.a].blk == cb)
            if (int q = (int)f.num(d->b) & (n - 1); s >= q && s) return field(i.to, d->a, i.cls, s - q, n - s, i.op == Sar);
          return shift(i.to, i.a, i.cls, i.op, s);
        }
        MIns o = make(MShift, i.cls, i.to);
        o.alu = i.op;
        o.b = use(i.b, W);
        o.a = use(i.a, i.cls);
        return out(o);
      }
      case Mulh: {
        MIns o = make(MMulh, i.cls, i.to);
        o.sign = i.sign;
        o.b = use(i.b, i.cls);
        o.a = use(i.a, i.cls);
        return out(o);
      }
      case Cmp: {
        MIns o = make(MSet, W, i.to);
        push(o);
        size_t at = cur->ins.size() - 1;
        uint8_t cc = compare(i, p);
        cur->ins[at].cc = cc;
        return;
      }
      case Xadd: case Cmpxchg1: return atomic(i);
      case Load: case Vload: return load(i.to, i.cls, i, i.sign);
      case Ext:
        if (Ins *l = loaded(i.a, p); l && l->size == i.size && !isfp(l->cls)) return load(i.to, i.cls, *l, i.sign);
        return extend(i.to, i.a, i.cls, i.size, i.sign);
      case Exts: case Truncd: case Ftosi: case Ftoui: case Sitof: case Uitof: {
        MIns o = make(MCvt, i.cls, i.to);
        o.afp = isfp(i.acls);
        o.size = i.acls == L || i.acls == D ? 8 : 4;
        o.sign = i.op == Ftosi || i.op == Sitof;
        o.a = use(i.a, i.acls);
        return out(o);
      }
      case Vec: {   // (the vectorizer's, with -V: the operations it has for RVV, of the 16 bytes of a v register)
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
    o.sign = sign;
    o.vol = l.op == Vload;
    o.mem = address(l.a, l.size);
    out(o);
  }
};

}  // namespace

std::unique_ptr<Sel> a64_sel(Module &m, Fn &f, Pool &pool) { return std::make_unique<A64Sel>(m, f, pool); }

}  // namespace cg
