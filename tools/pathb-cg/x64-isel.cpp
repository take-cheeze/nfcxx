// The instruction selection for x86-64 (the walk is isel.h's).
#include "isel.h"

namespace cg {

namespace {

// (what is this near to a symbol is in reach where the symbol is: the code model's rule)
inline bool near(int64_t v) { return v > -(1 << 24) && v < (1 << 24); }

constexpr Sel::Regs Sysv{RAX, XMM0, RDI, RAX, {RAX, RDX}, {RDI, RSI}, bit(RDI) | bit(RSI) | bit(RCX), true, 176};

constexpr Sel::Regs Win{RAX, XMM0, RCX, RAX, {RAX, RDX}, {RDI, RSI}, bit(RDI) | bit(RSI) | bit(RCX), true, 0, false, 32};

constexpr Sel::Regs I386{RAX, NoReg, RAX, NoReg, {NoReg, NoReg}, {RDI, RSI}, bit(RDI) | bit(RSI) | bit(RCX), true, 0};

struct X64Sel : Sel {
  bool win, ia32;
  X64Sel(Module &mod, Fn &fn, Pool &p) : Sel(mod, fn, p, mod.opt.ia32 ? &Mi32 : mod.opt.win ? &Mw64 : &Mx64), win(mod.opt.win), ia32(mod.opt.ia32) {
    rg = ia32 ? &I386 : win ? &Win : &Sysv;
  }

  // ---- addresses

  bool addr(Ref r, Mem &a, int scale, int depth, bool low) {
    if (r < 0) {
      const Con &c = f.con[~r];
      if (c.sym < 0) {
        int64_t v;
        if (low) v = (int32_t)((uint32_t)a.disp + (uint32_t)c.v * (uint32_t)scale);
        else if (__builtin_mul_overflow(c.v, (int64_t)scale, &v) || __builtin_add_overflow(v, a.disp, &v) || !i32(v)) return false;
        a.disp = v;
        return true;
      }
      if (scale != 1 || a.sym >= 0 || ((a.base || a.index) && !ia32) || a.slot >= 0 || c.thread || (c.ext && !m.opt.abs) || !near(a.disp + c.v)) return false;
      a.sym = c.sym;
      a.disp += c.v;
      return true;
    }
    if (a.sym >= 0 && !ia32) return false;
    if (obj[r] >= 0 && scale == 1 && a.slot < 0 && !a.base && a.sym < 0) {
      a.slot = obj[r];
      return true;
    }
    Ins *d = obj[r] >= 0 ? nullptr : def(r);
    if (d && depth < 6 && (low || d->cls == L)) {
      Mem save = a;
      int64_t k;
      if (d->op == Add && (f.isnum(d->b) || foldable(r, d))) {
        // (the constant first: it needs no room)
        if (addr(d->b, a, scale, depth + 1, low) && addr(d->a, a, scale, depth + 1, low)) return true;
        a = save;
      } else if (d->op == Shl && f.isnum(d->b) && (k = f.num(d->b)) >= 0 && k <= 3 && (scale << k) <= 8 && foldable(r, d)) {
        if (addr(d->a, a, scale << k, depth + 1, low)) return true;
        a = save;
      }
    }
    if (scale == 1 && !a.base && a.slot < 0) a.base = r;
    else if (!a.index && scale <= 8) {
      a.index = r;
      a.scale = (uint8_t)scale;
    } else if (!a.base && a.slot < 0 && a.scale == 1 && scale > 1) {
      a.base = a.index;
      a.index = r;
      a.scale = (uint8_t)scale;
    } else
      return false;
    return true;
  }
  Mem address(Ref r, int = 0) override {
    Mem a;
    a.on = true;
    if (!addr(r, a, 1, 0, ia32)) {
      a = Mem();
      a.on = true;
      a.base = use(r, L);
      return a;
    }
    return commit(a);
  }
  Mem commit(Mem a) {
    if (a.base) need[a.base] = 1;
    if (a.index) need[a.index] = 1;
    if (!a.base && !a.index && a.slot < 0 && a.sym < 0) {
      a.base = use(f.number(a.disp), L);
      a.disp = 0;
    }
    return a;
  }
  // ---- comparisons

  // Emits the comparison; returns the condition to test. Nothing that changes the flags comes behind it: the operands that were
  // pending go before it.
  uint8_t compare(const Ins &c, int32_t p) {
    uint8_t cc = c.cc, k = c.acls;
    Ref a = c.a, b = c.b;
    twice = f.tmp[c.to].nuse > 1;
    struct Off { bool &b; ~Off() { b = false; } } off{twice};
    if (isfp(k)) {
      if (cc == CcB || cc == CcBE) {   // a < b as b > a: false when they are unordered
        std::swap(a, b);
        cc = cc == CcB ? CcA : CcAE;
      }
      MIns i = make(MCmp, k);
      if (Ins *d = loaded(b, p, k)) i.mem = address(d->a);
      else if (f.isnum(b) && (k == S ? (int32_t)f.num(b) != 0 : f.num(b) != 0)) {
        i.mem.on = true;
        i.mem.fcon = pool.get(k == S ? (int64_t)(uint32_t)f.num(b) : f.num(b), k == S ? 4 : 8);
      } else i.b = use(b, k), i.bmem = true;
      i.a = use(a, k);
      out(i);
      return cc;
    }
    int64_t v;
    bool eq = cc == CcE || cc == CcNE;
    if (isimm(b, k, &v)) {
      if (v == 0 && eq)
        if (Ins *d = def(a); d && d->op == And && d->cls == k && !need[a] && f.tmp[a].blk == cb && f.tmp[a].nuse <= 2) {
          int64_t w = 0;
          MIns i = make(MTest, k);
          if (isimm(d->b, k, &w)) {
            i.hasimm = true;
            i.imm = w;
            Ins *l = f.tmp[a].nuse == 1 ? loaded(d->a, p) : nullptr;
            if (l && l->cls == k && (l->size == i.sz || (w >= 0 && w < (1ll << (8 * l->size - 1))))) {
              i.sz = l->size;
              i.memfirst = true;
              i.mem = address(l->a);
              out(i);
              return cc;
            }
          } else
            i.b = use(d->b, k);
          i.a = use(d->a, k);
          if (i.hasimm && w >= 0 && w < 128) i.sz = 1;   // (the low byte is enough)
          out(i);
          return cc;
        }
      MIns i = make(MCmp, k);
      i.hasimm = true;
      i.imm = v;
      Ins *l = loaded(a, p);
      if (l && l->cls != L && k == L) l = nullptr;
      // (a load wider than the compare stays in its register: folded, the compare would read all of it)
      if (l && l->size > i.sz) l = nullptr;
      if (l && l->size < i.sz) {
        // a narrow value against a constant that it can have
        int n = 8 * l->size;
        if (l->sign ? v >= -(1ll << (n - 1)) && v < (1ll << (n - 1)) && (eq || cc >= CcL) : v >= 0 && v < (1ll << n)) {
          if (!l->sign && cc >= CcL) cc = cc == CcL ? CcB : cc == CcGE ? CcAE : cc == CcLE ? CcBE : CcA;
          i.sz = l->size;
          if (!l->sign) i.imm = n == 8 ? (int64_t)(int8_t)v : n == 16 ? (int64_t)(int16_t)v : v;
        } else
          l = nullptr;
      }
      if (l) {
        i.memfirst = true;
        i.mem = address(l->a);
        out(i);
        return cc;
      }
      if (v == 0) {   // test: shorter
        i.op = MTest;
        i.hasimm = false;
        i.a = i.b = use(a, k);
        out(i);
        return cc;
      }
      i.a = use(a, k);
      i.amem = true;
      out(i);
      return cc;
    }
    MIns i = make(MCmp, k);
    if (Ins *l = loaded(b, p, k)) {
      i.mem = address(l->a);
      i.a = use(a, k);
    } else if (Ins *l2 = loaded(a, p, k)) {
      i.memfirst = true;
      i.mem = address(l2->a);
      i.b = use(b, k);
    } else {
      i.a = use(a, k);
      i.b = use(b, k);
      i.bmem = true;
    }
    out(i);
    return cc;
  }

  // The branch's value is the overflow of a signed sum or difference made in this block, as two exclusive-ors and the sign
  // of their conjunction tell it (`((a ^ s) & (b ^ s)) < 0` for s = a + b, `((a ^ b) & (a ^ s)) < 0` for s = a - b): the
  // flag of the addition itself. Nothing but those instructions is between the sum and the block's end, so nothing else
  // sets the flags behind it (the allocator's moves and constants leave them: Emit::flags). Returns the condition, or 255.
  Ref flagged = 0;   // the sum whose instruction has to set the flags: an add or a sub, not an lea
  uint8_t overflow(const Ins &c) {
    if (ia32 && c.acls != W) return 255;
    if (c.cc != CcL && c.cc != CcGE) return 255;
    if ((c.acls != L && c.acls != W) || !f.isnum(c.b) || f.num(c.b) != 0 || c.a <= 0) return 255;
    auto here = [&](Ref r, uint8_t op) -> Ins * {
      Ins *d = def(r);
      return d && d->op == op && d->cls == c.acls && f.tmp[r].blk == cb ? d : nullptr;
    };
    auto once = [&](Ref r) { return f.tmp[r].nuse == 1 && !need[r]; };
    auto trunc = [](int64_t v, uint8_t k) { return k == W ? (int64_t)(int32_t)v : v; };
    Ins *both = here(c.a, And);
    if (!both || !once(c.a) || both->a <= 0 || both->b <= 0 || both->a == both->b) return 255;
    Ins *x = here(both->a, Xor), *y = here(both->b, Xor);
    if (!x || !y || !once(both->a) || !once(both->b) || f.tmp[c.to].nuse != 1) return 255;
    for (int turn = 0; turn < 4; turn++) {
      const Ins *xs = turn & 2 ? y : x, *ys = turn & 2 ? x : y;
      const Ref s = turn & 1 ? xs->b : xs->a, xo = turn & 1 ? xs->a : xs->b;   // xs = s ^ xo
      if (s <= 0) continue;
      Ins *sum = here(s, Add);
      if (sum) {   // ys = s ^ the other operand; or a difference by a number, written as the sum with its negative
        const Ref yo = ys->a == s ? ys->b : ys->b == s ? ys->a : 0;
        const bool plain = yo && ((sum->a == xo && sum->b == yo) || (sum->a == yo && sum->b == xo));
        const Ref k = ys->a == sum->a ? ys->b : ys->b == sum->a ? ys->a : 0;
        const bool less = xo == sum->a && sum->a > 0 && k && f.isnum(k) && f.isnum(sum->b) && f.num(sum->b) != INT64_MIN &&
                          trunc(f.num(k), c.acls) == trunc(-f.num(sum->b), c.acls) && trunc(f.num(k), c.acls) != (c.acls == W ? INT32_MIN : INT64_MIN);
        if (!plain && !less) continue;
      } else if ((sum = here(s, Sub))) {   // xs = s ^ a, ys = a ^ b
        if (xo != sum->a || !((ys->a == sum->a && ys->b == sum->b) || (ys->a == sum->b && ys->b == sum->a))) continue;
        if (sum->a <= 0) continue;
      } else
        continue;
      if (f.isnum(sum->b) && f.num(sum->b) == 0) continue;   // (no instruction: no flags)
      // between the sum and the end: the four instructions only
      const int32_t at = f.tmp[s].ins;
      const std::vector<Ins> &v = f.blk[cb].ins;
      bool clear = at >= 0;
      for (size_t k = (size_t)at + 1; clear && k < v.size(); k++)
        clear = v[k].op == Nop || &v[k] == x || &v[k] == y || &v[k] == both || &v[k] == &c;
      if (!clear) continue;
      flagged = s;
      need[s] = 1;
      return c.cc == CcL ? CcO : invert(CcO);
    }
    return 255;
  }

  // Emits what tells whether R is 0; returns the condition for not.
  uint8_t condition(Ref r, int32_t p) override {
    Ins *d = def(r);
    if (d && d->op == Cmp && f.tmp[r].blk == cb)
      if (uint8_t cc = overflow(*d); cc != 255) return cc;
    if (d && d->op == Cmp && (f.tmp[r].blk == cb || f.tmp[r].nuse == 1)) return compare(*d, p);
    // a comparison with a number, made in another block and read more than once: compared again here (an instruction, as
    // the test of its truth is), so that a truth every reader of which is a branch is never made
    if (int64_t v; d && d->op == Cmp && !isfp(d->acls) && d->a > 0 && isimm(d->b, d->acls, &v)) return compare(*d, p);
    MIns o = make(MTest, W);
    o.a = o.b = use(r, W);
    out(o);
    return CcNE;
  }
  void select1(MIns &o, const Ins &i) override {
    o.tied = o.bmem = true;
    o.a = use(i.b, i.cls);
    o.b = use(i.a, i.cls);
  }

  // ---- instructions

  void lea(const Ins &i, Mem a) {
    MIns o = make(MLea, i.cls, i.to);
    o.mem = commit(a);
    out(o);
  }

  void add(const Ins &i, int32_t p) {
    if (Ins *l = loaded(i.b, p, i.cls)) return alu(i, AluAdd, i.a, l);
    if (Ins *l = loaded(i.a, p, i.cls); l && !f.isnum(i.b)) return alu(i, AluAdd, i.b, l);
    Mem a;
    a.on = true;
    bool low = i.cls == W;
    if (!(i.a < 0 && i.b < 0) && addr(i.b, a, 1, 1, low) && addr(i.a, a, 1, 1, low)) {   // (two symbols: no address has room for both)
      if (a.slot >= 0 || a.sym >= 0 || (a.index && (a.scale > 1 || a.disp || !a.base))) return lea(i, a);
      MIns o = make(MAdd, i.cls, i.to);
      if (a.base && a.index) {
        need[a.base] = need[a.index] = 1;
        o.a = a.base;
        o.b = a.index;
        return out(o);
      }
      if (a.base) {
        need[a.base] = 1;
        o.a = a.base;
        o.hasimm = true;
        o.imm = a.disp;
        return out(o);
      }
    }
    MIns o = make(MAdd, i.cls, i.to);
    o.b = use(i.b, i.cls);
    o.a = use(i.a, i.cls);
    out(o);
  }
  void alu(const Ins &i, uint8_t op, Ref a, Ins *load) {
    MIns o = make(MAlu, i.cls, i.to);
    o.alu = op;
    o.tied = true;
    o.amem = true;
    o.mem = address(load->a);
    o.a = use(a, i.cls);
    out(o);
  }
  void binary(const Ins &i, int32_t p, uint8_t op, bool comm) {
    int64_t v;
    bool fp = isfp(i.cls);
    MIns o = make(MAlu, i.cls, i.to);
    o.alu = op;
    o.tied = true;
    o.comm = comm;
    o.amem = true;
    if (!fp && isimm(i.b, i.cls, &v)) {
      o.hasimm = true;
      o.imm = v;
    } else if (Ins *l = loaded(i.b, p, i.cls)) return alu(i, op, i.a, l);
    else if (Ins *l2 = comm ? loaded(i.a, p, i.cls) : nullptr) return alu(i, op, i.b, l2);
    else if (fp && i.b < 0 && f.isnum(i.b) && f.num(i.b)) {
      o.mem.on = true;
      o.mem.fcon = pool.get(i.cls == S ? (int64_t)(uint32_t)f.num(i.b) : f.num(i.b), o.sz);
    } else {
      o.b = use(i.b, i.cls);
      o.bmem = true;
    }
    o.a = use(i.a, i.cls);
    out(o);
  }
  void multiply(const Ins &i, int32_t p) {
    int64_t v;
    if (isfp(i.cls)) return binary(i, p, AluFmul, true);
    if (!isimm(i.b, i.cls, &v)) return binary(i, p, AluImul, true);
    int64_t odd = v;
    int sh = 0;
    while (odd && !(odd & 1)) odd >>= 1, sh++;
    Ins *l = loaded(i.a, p, i.cls);
    if (!l && (odd == 3 || odd == 5 || odd == 9)) {
      int32_t t = sh ? newv(i.cls) : i.to;
      if (sh) shift(i.to, t, i.cls, Shl, sh);
      MIns o = make(MLea, i.cls, t);
      o.mem.on = true;
      o.mem.base = o.mem.index = use(i.a, i.cls);
      o.mem.scale = (uint8_t)(odd - 1);
      return out(o);
    }
    MIns o = make(MMulImm, i.cls, i.to);
    o.imm = v;
    if (l) o.mem = address(l->a);
    else o.a = use(i.a, i.cls), o.amem = true;
    out(o);
  }
  void divide(const Ins &i, int32_t p) {
    if (isfp(i.cls)) {
      if (i.op != Div) throw Error{"a remainder of floats"};
      return binary(i, p, AluFdiv, false);
    }
    MIns o = make(MDiv, i.cls, i.to);
    o.sign = i.op == Div || i.op == Rem;
    o.fd = i.op == Div || i.op == Udiv ? RAX : RDX;
    o.fa = RAX;
    o.early = true;
    o.clob = bit(RAX) | bit(RDX);
    if (Ins *l = loaded(i.b, p, i.cls)) o.mem = address(l->a);
    else o.b = use(i.b, i.cls), o.bmem = true;
    o.a = use(i.a, i.cls);
    out(o);
  }
  void convert(const Ins &i, int32_t p) {
    MIns o = make(MCvt, i.cls, i.to);
    o.afp = isfp(i.acls);
    o.size = i.acls == L || i.acls == D ? 8 : 4;
    if (Ins *l = loaded(i.a, p, i.acls)) o.mem = address(l->a);
    else o.a = use(i.a, i.acls), o.amem = true;
    out(o);
  }

  void store(const Ins &i, int32_t p) override {
    MIns o = make(MStore, i.cls);
    o.size = i.size;
    Ref v = i.a;
    if (!isfp(i.cls)) {
      // the low bytes of an extended value are those of the value
      for (Ins *d = def(v); d && !need[v] && ((d->op == Ext && d->size >= i.size) || (d->op == And && f.isnum(d->b) && i.size < 8 && (~f.num(d->b) & ((1ll << (8 * i.size)) - 1)) == 0)) && d->a > 0; d = def(v)) v = d->a;
      if (rmw(i, p, v)) return;
    }
    if (f.isnum(v) && i.size <= 8) {
      int64_t x = f.num(v);
      if (i.size == 4) x = (int32_t)x;
      else if (i.size == 2) x = (int16_t)x;
      else if (i.size == 1) x = (int8_t)x;
      if (i32(x)) {
        o.fp = false;
        o.hasimm = true;
        o.imm = x;
      }
    }
    if (!o.hasimm) o.a = use(v, i.cls);
    o.mem = address(i.b);
    out(o);
  }
  // mem = mem op v
  bool rmw(const Ins &i, int32_t p, Ref v) {
    Ins *d = def(v);
    if (!d || need[v] || f.tmp[v].nuse != 1 || f.tmp[v].blk != cb) return false;
    uint8_t op;
    switch (d->op) {
      case Add: op = AluAdd; break;
      case Sub: op = AluSub; break;
      case And: op = AluAnd; break;
      case Or: op = AluOr; break;
      case Xor: op = AluXor; break;
      default: return false;
    }
    Ref y = d->b;
    Ins *l = loaded(d->a, p);
    if (!l || l->size != i.size || l->a != i.b) {
      if (d->op == Sub) return false;
      l = loaded(d->b, p);
      if (!l || l->size != i.size || l->a != i.b) return false;
      y = d->a;
    }
    MIns o = make(MAluMem, i.cls);
    o.alu = op;
    o.size = i.size;
    int64_t k;
    if (isimm(y, i.cls, &k)) {
      if (i.size == 1) k = (int8_t)k;
      else if (i.size == 2) k = (int16_t)k;
      o.hasimm = true;
      o.imm = k;
    } else {
      if (y > 0 && need[y] == 0 && def(y) && def(y)->op == Alloc) return false;
      o.a = use(y, i.cls);
    }
    o.mem = address(i.b);
    out(o);
    return true;
  }
  bool immstore(int64_t) const override { return true; }
  void copy(const Mem &d, const Mem &s, uint32_t n, std::vector<MIns> &to, bool up) override {
    struct Piece { uint32_t off; uint8_t size; };
    std::vector<Piece> parts;
    uint32_t o = 0;
    for (uint8_t z : {16, 8, 4, 2, 1})
      while (n - o >= z && fits(z)) {
        parts.push_back({o, z});
        o += z;
      }
    if (!up) std::reverse(parts.begin(), parts.end());
    for (const Piece &p : parts) {
      uint8_t c = p.size == 16 ? X : p.size == 8 ? L : W;
      int32_t v = newv(c);
      MIns st = make(MStore, c), ld = make(MLoad, c, v);
      st.size = ld.size = p.size;
      st.a = v;
      st.mem = d;
      ld.mem = s;
      st.mem.disp += p.off;
      ld.mem.disp += p.off;
      to.push_back(st);
      to.push_back(ld);
    }
  }

  // System V: up to 6 and 8 registers; an aggregate has each of its eightbytes in one, or all of it is on the stack.
  static constexpr int8_t intargs[6] = {RDI, RSI, RDX, RCX, R8, R9};
  // Windows: four arguments in registers, of the one or the other kind by their place. An aggregate is one of them when it has the
  // size of a number, else a copy of the caller's whose address is passed; a 128-bit integer comes back in xmm0, as gcc has it.
  static bool number(const Type &t) { return !t.dark && (t.size == 1 || t.size == 2 || t.size == 4 || t.size == 8); }
  static bool i128(const Type &t) { return t.name == "__nfcxx_i128"; }
  bool inmem(const Type &t) const override { return ia32 ? true : win ? !number(t) && !i128(t) : t.inmem; }
  std::vector<Place> winplaces(const ArgTypes &args, bool hidden, Taken *tk) {
    static constexpr int8_t Int[4] = {RCX, RDX, R8, R9};
    int n = hidden ? 1 : 0;
    std::vector<Place> out;
    for (auto &a : args) {
      Place p;
      bool fp = a.second < 0 && isfp(a.first);
      p.ptr = a.second >= 0 && !number(m.types[a.second]);
      uint32_t size = a.second >= 0 && !p.ptr ? m.types[a.second].size : 8;
      if (n >= 4) p.off = 8 * n;
      else if (fp) {
        p.add(XMM0 + n, a.first, 0, 8);
        if (named != INT32_MAX && a.first == D) p.add(Int[n], L, 0, 8);
      } else
        p.add(Int[n], a.second < 0 ? a.first : (uint8_t)L, 0, size);
      n++;
      out.push_back(p);
    }
    *tk = {n, 0, 8 * (uint32_t)std::max(n, 4)};
    return out;
  }
  // i386: all of them on the stack, an aggregate as its words, the address of a result in memory (every aggregate is) first. With
  // -mregparm=3 the first three words are in registers, until there is an argument that has not enough of them for it all.
  std::vector<Place> places32(const ArgTypes &args, bool hidden, bool variadic, Taken *tk) {
    static constexpr int8_t Int[3] = {RAX, RDX, RCX};
    int left = m.opt.regparm && !variadic ? 3 : 0, n = 0;
    if (hidden && left) left--, n++;
    tk->hidden = hidden && !n;
    uint32_t off = tk->hidden ? 4 : 0;
    std::vector<Place> out;
    int second = 0;   // the high half of a long: behind its low one, 1: in a register, 2: on the stack
    for (auto &a : args) {
      Place p;
      uint32_t size = a.second >= 0 ? (m.types[a.second].size + 3) & ~3u : a.pair ? 8 : 4;
      int words = (int)(size / 4);
      if (second == 1 || (!second && words <= left)) {
        if (!second) left -= words;
        if (a.second < 0) p.add(Int[n++], W, 0, 4);
        else
          for (int k = 0; k < words; k++) p.add(Int[n++], L, 4 * k, std::min(m.types[a.second].size - 4 * k, 4u));
        second = a.pair ? 1 : 0;
      } else {
        left = 0;
        p.off = (int32_t)off;
        off += a.second >= 0 ? size : 4;
        second = a.pair ? 2 : 0;
      }
      out.push_back(p);
    }
    tk->ni = n;
    tk->stack = off;
    return out;
  }
  std::vector<Place> places(const ArgTypes &args, bool hidden, Taken *tk) override {
    if (win) return winplaces(args, hidden, tk);
    if (ia32) return places32(args, hidden, named != INT32_MAX, tk);
    int ni = hidden ? 1 : 0, ns = 0;
    uint32_t off = 0;
    std::vector<Place> out;
    for (auto &a : args) {
      Place p;
      if (a.second < 0) {
        if (isfp(a.first) ? ns < 8 : ni < 6) p.add(isfp(a.first) ? XMM0 + ns++ : intargs[ni++], a.first, 0, 8);
        else {
          p.off = (int32_t)off;
          off += 8;
        }
      } else {
        const Type &t = m.types[a.second];
        int n = t.size > 8 ? 2 : 1, wi = 0, ws = 0;
        if (!t.inmem)
          for (int k = 0; k < n; k++) isfp(t.cls[k]) ? ws++ : wi++;
        if (!t.inmem && ni + wi <= 6 && ns + ws <= 8) {
          for (int k = 0; k < n; k++) p.add(isfp(t.cls[k]) ? XMM0 + ns++ : intargs[ni++], t.cls[k], 8 * k, std::min(t.size - 8 * k, 8u));
        } else {
          uint32_t al = t.align < 8 ? 8 : t.align > 16 ? 16 : t.align;   // (QBE's, and that of its callers and callees)
          off = (off + al - 1) & ~(al - 1);
          p.off = (int32_t)off;
          off += (t.size + 7) & ~7u;
        }
      }
      out.push_back(p);
    }
    *tk = {ni, ns, off};
    return out;
  }
  Place result(const Type &t) override {
    Place p;
    if (win) {
      if (i128(t)) p.add(XMM0, X, 0, 16);
      else p.add(RAX, L, 0, t.size);
      return p;
    }
    int ni = 0, ns = 0;
    for (uint32_t k = 0; k < (t.size > 8 ? 2 : 1); k++) p.add(isfp(t.cls[k]) ? XMM0 + ns++ : ni++ ? RDX : RAX, t.cls[k], 8 * k, std::min(t.size - 8 * k, 8u));
    return p;
  }

  void operation(const Ins &i, int32_t p) override {
    switch (i.op) {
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
        ci.uses = {{at.d, (int8_t)RDI}, {fn.d, mf.mc->itmp}};
        mf.calls.push_back(std::move(ci));
        mf.hascall = true;
        push(o);
        push(fn);
        return push(at);
      }
      case Xadd: {
        MIns o = make(MXadd, i.cls, i.to);
        o.tied = true;
        o.mem = address(i.a);
        o.a = use(i.b, i.cls);
        return out(o);
      }
      case Cmpxchg1: {
        Ins *e = def(i.a);
        if (!e || e->op != Cmpxchg0) throw Error{"a cmpxchg1 whose first operand is no cmpxchg0"};
        MIns o = make(MCmpxchg, i.cls, i.to);
        o.fa = RAX;
        o.fd = RAX;
        o.clob = bit(RAX);
        o.a = use(e->b, i.cls);
        o.b = use(i.b, i.cls);
        o.mem = address(e->a);
        return out(o);
      }
      case Vastart: {
        Mem a = address(i.a);
        std::vector<MIns> made;
        made.swap(pend);
        if (win || ia32) {   // (one address: its arguments that came in registers are below the others)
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
        for (int k = 0; k < 2; k++) {   // the caller's arguments, the save area
          MIns st = put(8, 8 + 8 * k), la = make(MLea, L, st.a = newv(L));
          la.mem.on = true;
          la.mem.slot = k ? mf.vaobj : over;
          push(st);
          push(la);
          MIns o = put(4, 4 * k);
          o.hasimm = true;
          o.imm = k ? 48 + 16 * mf.vafp : 8 * mf.vaint;
          push(o);
        }
        pend.swap(made);
        return flush();
      }
      case Add: return isfp(i.cls) ? binary(i, p, AluFadd, true) : i.to == flagged ? binary(i, p, AluAdd, true) : add(i, p);
      case Sub: return binary(i, p, isfp(i.cls) ? AluFsub : AluSub, false);
      case Mul: return multiply(i, p);
      case Div: case Rem: case Udiv: case Urem: return divide(i, p);
      case And:
        if (int64_t v; f.isnum(i.b) && ((v = f.num(i.b)) == 0xff || v == 0xffff || (i.cls == L && v == 0xffffffffll))) {
          return extend(i.to, i.a, i.cls, v == 0xff ? 1 : v == 0xffff ? 2 : 4, false);
        }
        return binary(i, p, AluAnd, true);
      case Or: case Xor: {
        if ((i.cls == W || i.cls == L) && i.a > 0 && i.b > 0) {
          Ins *da = def(i.a), *db = def(i.b);
          if (da && db && da->cls == i.cls && db->cls == i.cls) {
            Ins *sl = nullptr, *sr = nullptr;
            if (da->op == Shl && db->op == Shr) sl = da, sr = db;
            else if (da->op == Shr && db->op == Shl) sl = db, sr = da;
            if (sl && sl->a == sr->a && sl->a > 0 && f.isnum(sl->b) && f.isnum(sr->b)) {
              int64_t w = i.cls == L ? 64 : 32;
              int64_t c1 = f.num(sl->b), c2 = f.num(sr->b);
              if (c1 > 0 && c1 < w && c1 + c2 == w) {
                MIns o = make(MShift, i.cls, i.to);
                o.alu = Rol;
                o.tied = true;
                o.hasimm = true;
                o.imm = c1;
                o.a = use(sl->a, i.cls);
                return out(o);
              }
            }
          }
        }
        return binary(i, p, i.op == Or ? AluOr : AluXor, true);
      }
      case Neg: {
        if (isfp(i.cls)) {
          MIns o = make(MAlu, i.cls, i.to);
          o.alu = AluFxor;
          o.tied = true;
          o.mem.on = true;
          o.mem.fcon = pool.get(i.cls == S ? (int64_t)0x80000000ll : INT64_MIN, 16);
          o.a = use(i.a, i.cls);
          return out(o);
        }
        MIns o = make(MUn, i.cls, i.to);
        o.tied = true;
        o.amem = true;
        o.a = use(i.a, i.cls);
        return out(o);
      }
      case Shl: case Shr: case Sar: {
        if (i.op == Shl && f.isnum(i.b) && f.num(i.b) == 1 && i.to == returned) {   // (into the result's register at once)
          MIns o = make(MLea, i.cls, i.to);
          o.mem.on = true;
          o.mem.base = o.mem.index = use(i.a, i.cls);
          return out(o);
        }
        if (f.isnum(i.b)) return shift(i.to, i.a, i.cls, i.op, f.num(i.b));
        MIns o = make(MShift, i.cls, i.to);
        o.alu = i.op;
        o.tied = true;
        o.fb = RCX;
        o.b = use(i.b, W);
        o.a = use(i.a, i.cls);
        return out(o);
      }
      case Bsf: {
        MIns o = make(MUn, i.cls, i.to);
        o.alu = Bsf;
        o.a = use(i.a, i.cls);
        return out(o);
      }
      case Mulh: {
        MIns o = make(MMulh, i.cls, i.to);
        o.sign = i.sign;
        o.fa = RAX;
        o.fd = RDX;
        o.clob = bit(RAX) | bit(RDX);
        o.b = use(i.b, i.cls);
        o.bmem = true;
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
      case Load: case Vload: {
        MIns o = make(MLoad, i.cls, i.to);
        o.size = i.size;
        o.sign = i.sign;
        o.mem = address(i.a);
        return out(o);
      }
      case Ext: {
        if (Ins *l = loaded(i.a, p); l && l->size == i.size) {
          MIns o = make(MLoad, i.cls, i.to);
          o.size = i.size;
          o.sign = i.sign;
          o.mem = address(l->a);
          return out(o);
        }
        return extend(i.to, i.a, i.cls, i.size, i.sign);
      }
      case Fmin: case Fmax: return binary(i, p, i.op == Fmin ? AluFmin : AluFmax, false);
      case Fma: {   // vfmadd213: d = d * a + b, with d tied to a (the first of the mul's operands) and b the addend (aux)
        MIns o = make(MAlu, i.cls, i.to);
        o.alu = AluFma;
        o.tied = true;
        o.amem = true;
        o.bmem = true;
        o.cmem = true;
        o.a = use(i.a, i.cls);
        o.b = use(i.aux, i.cls);
        o.c = use(i.b, i.cls);
        return out(o);
      }
      case Fsqrt: case Fround: {
        MIns o = make(i.op == Fsqrt ? MSqrt : MRound, i.cls, i.to);
        if (i.op == Fround) o.imm = i.cc;
        o.afp = true;
        o.size = i.cls == D ? 8 : 4;
        if (Ins *l = loaded(i.a, p, i.cls)) o.mem = address(l->a);
        else o.a = use(i.a, i.cls), o.amem = true;
        return out(o);
      }
      case Exts: case Truncd: case Ftosi: case Sitof: return convert(i, p);
      case Ftoui: {
        if (i.cls != W) throw Error{"a conversion to an unsigned 64-bit integer"};
        MIns o = make(MCvt, L, i.to);
        o.afp = true;
        o.size = i.acls == D ? 8 : 4;
        o.a = use(i.a, i.acls);
        return out(o);
      }
      case Uitof: {
        if (i.acls != W) throw Error{"a conversion of an unsigned 64-bit integer"};
        int32_t t = newv(L);
        MIns o = make(MCvt, i.cls, i.to);
        o.size = 8;
        o.a = t;
        out(o);
        return extend(t, i.a, L, 4, false);
      }
      case Vec: {
        MIns o = make(MVec, i.cls, i.to);
        o.cc = i.cc;
        o.size = i.acls;
        if (i.cc == VFma) {   // vfmadd213: d = d * c + b, d tied to a (the first mul operand), b the addend (aux), c the second
          o.tied = true;
          o.amem = true;
          o.bmem = true;
          o.cmem = true;
          o.a = use(i.a, (uint8_t)X);
          o.b = use(i.aux, (uint8_t)X);
          o.c = use(i.b, (uint8_t)X);
          return out(o);
        }
        if (i.cc == VConst) {
          int64_t lo = f.num(i.a), hi = f.num(i.b);
          o.op = MImm;
          if (lo || hi) {
            o.op = MLoad;   // (a Y or Z: 16 bytes for each of its parts)
            o.size = 16;
            o.mem.on = true;
            o.mem.fcon = pool.get(lo, 16, hi);
          }
          return out(o);
        }
        o.a = use(i.a, i.cc == VBcast ? i.acls : (uint8_t)X);
        if (i.cc == VGather) {
          o.b = use(i.b, L);
          o.early = true;   // (d is not to be the register of the places)
          return out(o);
        }
        if (i.cc == VHalf && !i.aux) {
          o.op = MMov;
          return out(o);
        }
        if (i.cc < VBcast || i.cc == VMull || i.cc == VPack || i.cc == VShuf2 || i.cc == VPerm2 || i.cc == VCmpf || i.cc == VShufb || (i.cc >= VMulh && i.cc <= VMinmax && i.cc != VSqrt)) {
          o.tied = !f.blk[cb].wide;
          o.comm = i.cc == VAdd || i.cc == VMul || i.cc == VAnd || i.cc == VOr || i.cc == VXor || i.cc == VEq || i.cc == VMulh || i.cc == VMinmax;
          if (Ref x = i.a, y = i.b; !o.tied && y) {   // (VEX: from any address)
            Ins *l = loaded(y, p);
            if (!l && (o.comm || i.cc == VMull)) l = loaded(x, p), std::swap(x, y);
            if (l && l->cls == i.cls && l->size == o.sz && x != y) {
              o.mem = address(l->a);
              o.a = use(x, X);
              o.imm = i.aux;
              return out(o);
            }
          }
        }
        if (i.b) o.b = use(i.b, X), o.bmem = f.blk[cb].wide && !o.tied;
        else o.hasimm = true;
        o.imm = i.aux;
        return out(o);
      }
      case Maskload: case Maskstore: {
        const bool to = i.op == Maskstore;
        MIns o = make(MVec, i.cls, i.to);
        o.cc = to ? VMaskstore : VMaskload;
        o.size = i.size;
        o.a = use(to ? i.a : i.b, X);
        if (to) o.b = use(i.aux, X);
        o.mem = address(to ? i.b : i.a);
        return out(o);
      }
      case Cast: {
        MIns o = make(MFmov, i.cls, i.to);
        o.afp = isfp(i.acls);
        o.a = use(i.a, i.acls);
        return out(o);
      }
    }
    throw Error{"an operation without a selection (" + std::to_string(i.op) + ")"};
  }
};

}  // namespace

std::unique_ptr<Sel> x64_sel(Module &m, Fn &f, Pool &pool) { return std::make_unique<X64Sel>(m, f, pool); }

static void coalesce_imm_stores(MFn &mf, Pool &pool) {
  auto is_qword_imm_store = [](const MIns &x) {
    return x.op == MStore && !x.fp && x.hasimm && x.size == 8 && x.mem.on &&
           x.mem.sym < 0 && x.mem.fcon < 0 && x.mem.out < 0 && !x.mem.index;
  };
  for (MBlk &b : mf.blk) {
    size_t n = b.ins.size();
    if (n < 2) continue;
    bool any = false;
    for (size_t i = 0; i < n; i++) {
      if (!is_qword_imm_store(b.ins[i])) continue;
      const bool slot_only = b.ins[i].mem.slot >= 0 && !b.ins[i].mem.base;
      size_t j = i + 1;
      while (j < n && slot_only && b.ins[j].op == MLea) j++;
      if (j < n && is_qword_imm_store(b.ins[j]) &&
          b.ins[i].imm == b.ins[j].imm &&
          b.ins[i].mem.slot == b.ins[j].mem.slot &&
          b.ins[i].mem.base == b.ins[j].mem.base &&
          b.ins[i].mem.disp <= INT32_MAX - 8 &&
          b.ins[j].mem.disp == b.ins[i].mem.disp + 8) {
        any = true;
        break;
      }
    }
    if (!any) continue;
    std::vector<MIns> out, run_stores, deferred;
    out.reserve(n);
    for (size_t i = 0; i < n;) {
      if (!is_qword_imm_store(b.ins[i])) {
        out.push_back(b.ins[i++]);
        continue;
      }
      run_stores.clear();
      deferred.clear();
      run_stores.push_back(b.ins[i]);
      const int64_t imm = b.ins[i].imm;
      const int32_t slot = b.ins[i].mem.slot;
      const int32_t base = b.ins[i].mem.base;
      const bool slot_only = slot >= 0 && !base;
      size_t j = i + 1;
      size_t last_store_j = i + 1;
      while (j < n) {
        if (is_qword_imm_store(b.ins[j]) &&
            b.ins[j].imm == imm &&
            b.ins[j].mem.slot == slot &&
            b.ins[j].mem.base == base &&
            run_stores.back().mem.disp <= INT32_MAX - 8 &&
            b.ins[j].mem.disp == run_stores.back().mem.disp + 8) {
          run_stores.push_back(b.ins[j]);
          last_store_j = ++j;
        } else if (slot_only && b.ins[j].op == MLea) {
          j++;
        } else {
          break;
        }
      }
      const size_t run = run_stores.size();
      const size_t min_run = imm == 0 ? 2 : 3;
      if (run < min_run) {
        for (size_t k = i; k < last_store_j; k++) out.push_back(b.ins[k]);
        i = last_store_j;
        continue;
      }
      // Collect any pure MLea instructions that appeared between i and last_store_j.
      // They neither read/write memory nor feed these slot-only immediate stores.
      for (size_t k = i; k < last_store_j; k++)
        if (b.ins[k].op == MLea) deferred.push_back(b.ins[k]);
      const int32_t v = (int32_t)mf.cls.size();
      mf.cls.push_back(X);
      mf.home.push_back(-1);
      MIns ld;
      ld.d = v;
      ld.sz = 16;
      ld.fp = true;
      ld.loc = run_stores[0].loc;
      if (imm == 0) {
        ld.op = MImm;
        ld.imm = 0;
      } else {
        ld.op = MLoad;
        ld.size = 16;
        ld.mem.on = true;
        ld.mem.fcon = pool.get(imm, 16, imm);
      }
      out.push_back(ld);
      size_t k = 0;
      for (; k + 1 < run; k += 2) {
        MIns st = run_stores[k];
        st.fp = true;
        st.hasimm = false;
        st.imm = 0;
        st.a = v;
        st.size = 16;
        st.sz = 16;
        out.push_back(st);
      }
      if (k < run) out.push_back(run_stores[k]);
      for (const MIns &d : deferred) out.push_back(d);
      i = last_store_j;
    }
    b.ins.swap(out);
  }
}

MFn select(Module &m, Fn &f, Pool &pool) {
  std::unique_ptr<Sel> s = m.opt.arch == A64 ? a64_sel(m, f, pool) : m.opt.arch == R64 ? r64_sel(m, f, pool) : m.opt.arch == CK ? csky_sel(m, f, pool) : m.opt.arch == MP ? mips_sel(m, f, pool) : x64_sel(m, f, pool);
  s->run();
  if (m.opt.arch == X64 && !m.opt.ia32 && !m.opt.nofp) coalesce_imm_stores(s->mf, pool);
  if (s->mf.mc->arch == R64 && std::find(s->mf.cls.begin(), s->mf.cls.end(), X) != s->mf.cls.end()) s->mf.mc = &Mr64v, s->mf.vector = true;
  if (s->mf.mc->arch == A64 && std::find(s->mf.cls.begin(), s->mf.cls.end(), X) != s->mf.cls.end()) s->mf.mc = &Ma64v;
  if (s->mf.mc->arch == CK && s->mf.dynamic) s->mf.mc = &Mcskyfp;
  if (s->mf.mc->arch == MP && s->mf.dynamic) s->mf.mc = &Mmipsfp;
  s->mf.locals = s->mf.objs.size();
  return std::move(s->mf);
}

}  // namespace cg
