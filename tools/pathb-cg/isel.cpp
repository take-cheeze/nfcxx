// The instruction selection: each block from its end, so that an instruction is known to be needed (and how) before it is reached. What an
// operand is made of goes into the instruction that reads it where the machine can: addresses, constants, loads, comparisons.
#include <algorithm>

#include "ir.h"

namespace cg {

namespace {

// (what is this near to a symbol is in reach where the symbol is: the code model's rule)
inline bool near(int64_t v) { return v > -(1 << 24) && v < (1 << 24); }
inline bool i32(int64_t v) { return v == (int64_t)(int32_t)v; }

struct Sel {
  Module &m;
  Fn &f;
  Pool &pool;
  MFn mf;
  std::vector<char> need;           // the temporaries that are read as registers
  std::vector<int32_t> obj;         // the frame object that a temporary is the address of, or -1
  std::vector<std::vector<int32_t>> ver;   // by block and instruction: how many before it write memory
  std::vector<MIns> pend;           // what makes the operands of the next instruction emitted
  MBlk *cur = nullptr;
  int32_t cb = 0;                   // the block, and the instruction the selection is at
  int32_t sret = 0;
  bool allocs = false;

  Sel(Module &mod, Fn &fn, Pool &p) : m(mod), f(fn), pool(p) {
    mf.f = &fn;
    mf.cls.resize(f.tmp.size());
    for (size_t i = 1; i < f.tmp.size(); i++) mf.cls[i] = f.tmp[i].cls == None ? (uint8_t)L : f.tmp[i].cls;
    need.resize(f.tmp.size());
    obj.assign(f.tmp.size(), -1);
    mf.home.assign(f.tmp.size(), -1);
  }

  int32_t newv(uint8_t c) {
    mf.cls.push_back(c);
    mf.home.push_back(-1);
    need.push_back(1);
    return (int32_t)mf.cls.size() - 1;
  }
  int32_t newobj(uint32_t size, uint32_t align) {
    mf.objs.push_back({size, align > 16 ? 16 : align});   // (QBE's, as the frame is)
    return (int32_t)mf.objs.size() - 1;
  }
  // (an object of whole eightbytes takes them from registers whatever its size is)
  static uint32_t whole(uint32_t size) { return size ? (size + 7) & ~7u : 8; }
  int32_t loc = 0;   // of what is selected
  void push(const MIns &i) {
    cur->ins.push_back(i);
    cur->ins.back().loc = loc;
  }
  void flush() {
    for (MIns &i : pend) push(i);
    pend.clear();
  }
  void out(const MIns &i) {
    push(i);
    flush();
  }
  static MIns make(uint8_t op, uint8_t c, int32_t d = 0) {
    MIns i;
    i.op = op;
    i.sz = c == L || c == D ? 8 : c == X ? 16 : 4;
    i.fp = isfp(c);
    i.d = d;
    return i;
  }

  void constant(int32_t v, const Con &c, uint8_t k) {
    MIns i = make(MImm, k, v);
    if (c.sym >= 0) {
      if (isfp(k)) throw Refuse{"a symbol as a float"};
      i.sz = 8;
      if (c.thread) i.op = MTls;
      else i.op = MLea;
      i.mem.on = true;
      i.mem.sym = c.sym;
      i.mem.disp = c.v;
      i.mem.thread = c.ext;   // (MTls: initial exec)
    } else if (isfp(k)) {
      int64_t v2 = k == S ? (int64_t)(uint32_t)c.v : c.v;
      if (v2) {
        i.op = MLoad;
        i.size = i.sz;
        i.mem.on = true;
        i.mem.fcon = pool.get(v2, i.sz);
      }
    } else {
      i.imm = k == W ? (int64_t)(int32_t)c.v : c.v;
    }
    pend.push_back(i);
  }
  // r in a register of class k
  int32_t use(Ref r, uint8_t k) {
    if (r > 0) {
      if (isfp(mf.cls[r]) != isfp(k)) throw Refuse{"an operand of another class"};
      need[r] = 1;
      return r;
    }
    if (r == 0) throw Error{"a missing operand"};
    int32_t v = newv(k);
    constant(v, f.con[~r], k);
    return v;
  }
  bool isimm(Ref r, uint8_t k, int64_t *v) {
    if (!f.isnum(r)) return false;
    int64_t x = k == W ? (int64_t)(int32_t)f.num(r) : f.num(r);
    *v = x;
    return i32(x);
  }
  Ins *def(Ref r) {
    if (r <= 0 || r >= (Ref)f.tmp.size()) return nullptr;
    const Tmp &t = f.tmp[r];
    return t.ins >= 0 ? &f.blk[t.blk].ins[t.ins] : nullptr;
  }
  int32_t version(int32_t p) const { return ver[cb][p]; }

  // ---- addresses

  bool foldable(Ref r, const Ins *d) {
    const Tmp &t = f.tmp[r];
    if (need[r] && !f.isnum(d->b)) return false;   // (it is in a register anyway)
    if (t.blk == cb) return true;
    return t.nuse == 1 && f.blk[t.blk].depth == f.blk[cb].depth;
  }
  // Adds r * scale to the address; false (and the address unchanged) when it has no room. low: only the low 32 bits matter.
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
      if (scale != 1 || a.sym >= 0 || a.base || a.index || a.slot >= 0 || c.thread || (c.ext && !m.opt.abs) || !near(a.disp + c.v)) return false;
      a.sym = c.sym;
      a.disp += c.v;
      return true;
    }
    if (a.sym >= 0) return false;
    if (obj[r] >= 0 && scale == 1 && a.slot < 0 && !a.base) {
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
  Mem address(Ref r) {
    Mem a;
    a.on = true;
    if (!addr(r, a, 1, 0, false)) {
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
  // The load that makes r, when the instruction at p can read the memory itself.
  Ins *loaded(Ref r, int32_t p) {
    Ins *d = def(r);
    if (!d || d->op != Load || twice) return nullptr;
    const Tmp &t = f.tmp[r];
    if (t.nuse != 1 || t.blk != cb || need[r] || version(t.ins) != version(p)) return nullptr;
    return d;
  }
  bool twice = false;   // (what is being selected is selected at another place too: it takes no loads)
  Ins *loaded(Ref r, int32_t p, uint8_t k) {
    Ins *d = loaded(r, p);
    if (!d) return nullptr;
    int n = k == L || k == D ? 8 : 4;
    return d->size == n && isfp(d->cls) == isfp(k) ? d : nullptr;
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
      if (l && l->size != i.sz) {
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

  // Emits what tells whether R is 0; returns the condition for not.
  uint8_t condition(Ref r, int32_t p) {
    Ins *d = def(r);
    if (d && d->op == Cmp && (f.tmp[r].blk == cb || f.tmp[r].nuse == 1)) return compare(*d, p);
    MIns o = make(MTest, W);
    o.a = o.b = use(r, W);
    out(o);
    return CcNE;
  }
  // The conditional moves that end at P and have one condition; returns the first one's place.
  int32_t selects(const Blk &b, int32_t p) {
    size_t from = cur->ins.size();
    int32_t c = b.ins[p].aux;
    for (;; p--) {
      const Ins &i = b.ins[p];
      if (need[i.to]) {
        MIns o = make(MCmov, i.cls, i.to);
        o.tied = o.bmem = true;
        o.a = use(i.b, i.cls);
        o.b = use(i.a, i.cls);
        push(o);
      }
      if (!p || b.ins[p - 1].op != Select || b.ins[p - 1].aux != c) break;
    }
    size_t to = cur->ins.size();
    if (from == to) return p;
    uint8_t cc = condition(c, p);
    for (size_t k = from; k < to; k++) cur->ins[k].cc = cc;
    return p;
  }

  // ---- instructions

  void lea(const Ins &i, Mem a) {
    MIns o = make(MLea, i.cls, i.to);
    o.mem = commit(a);
    out(o);
  }

  void add(const Ins &i, int32_t p) {
    if (f.con.size() && i.a < 0 && f.con[~i.a].sym >= 0 && !f.isnum(i.b) && i.b < 0) throw Refuse{"a sum of symbols"};
    if (Ins *l = loaded(i.b, p, i.cls)) return alu(i, AluAdd, i.a, l);
    if (Ins *l = loaded(i.a, p, i.cls); l && !f.isnum(i.b)) return alu(i, AluAdd, i.b, l);
    Mem a;
    a.on = true;
    bool low = i.cls == W;
    if (addr(i.b, a, 1, 1, low) && addr(i.a, a, 1, 1, low)) {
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
  void extend(int32_t to, Ref a, uint8_t cls, uint8_t size, bool sign) {
    MIns o = make(MExt, cls, to);
    o.size = size;
    o.sign = sign;
    o.a = use(a, W);
    out(o);
  }
  int32_t result = 0;   // the value that the block returns
  void shift(int32_t to, Ref a, uint8_t cls, uint8_t op, int64_t n) {
    MIns o = make(MShift, cls, to);
    o.alu = op;
    o.tied = true;
    o.amem = true;
    o.hasimm = true;
    o.imm = n & (cls == W ? 31 : 63);
    o.a = use(a, cls);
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
      if (i.op != Div) throw Refuse{"a remainder of floats"};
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

  void store(const Ins &i, int32_t p) {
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
  bool fits(uint8_t z) const { return z < 16 || !mf.nofp; }   // a copy in parts of so many bytes
  void blit(const Ins &i) {
    int32_t n = i.aux;
    if (n <= 0) return;
    if (n > 256) {
      MIns o = make(MCopyBig, L);
      o.fa = RDI;
      o.fb = RSI;
      o.imm = n;
      o.clob = bit(RDI) | bit(RSI) | bit(RCX);
      o.a = use(i.b, L);
      o.b = use(i.a, L);
      return out(o);
    }
    Mem d = address(i.b), s = address(i.a);
    std::vector<MIns> made;
    made.swap(pend);
    struct Part { int32_t off; uint8_t size; };
    std::vector<Part> parts;
    int32_t o = 0;
    for (uint8_t z : {16, 8, 4, 2, 1})
      while (n - o >= z && fits(z)) {
        parts.push_back({o, z});
        o += z;
      }
    for (size_t k = parts.size(); k-- > 0;) {
      uint8_t c = parts[k].size == 16 ? X : parts[k].size == 8 ? L : W;
      int32_t v = newv(c);
      MIns st = make(MStore, c), ld = make(MLoad, c, v);
      st.size = ld.size = parts[k].size;
      st.a = v;
      st.mem = d;
      ld.mem = s;
      st.mem.disp += parts[k].off;
      ld.mem.disp += parts[k].off;
      push(st);
      push(ld);
    }
    pend.swap(made);
    flush();
  }

  // The registers of the arguments (or parameters), as System V has them. For each: the registers of its parts, or the offset
  // on the stack.
  struct Place {
    int8_t r[2] = {NoReg, NoReg};
    int32_t off = -1;
  };
  static constexpr int8_t intargs[6] = {RDI, RSI, RDX, RCX, R8, R9};
  template <class A> std::vector<Place> places(const std::vector<A> &args, bool hidden, int *nfp, uint32_t *stack) {
    int ni = hidden ? 1 : 0, ns = 0;
    uint32_t off = 0;
    std::vector<Place> out;
    for (const A &a : args) {
      Place p;
      if (a.type < 0) {
        if (isfp(a.cls)) {
          if (ns < 8) p.r[0] = (int8_t)(XMM0 + ns++);
        } else if (ni < 6)
          p.r[0] = intargs[ni++];
        if (p.r[0] == NoReg) {
          p.off = (int32_t)off;
          off += 8;
        }
      } else {
        const Type &t = m.types[a.type];
        int n = t.size > 8 ? 2 : 1, wi = 0, ws = 0;
        if (!t.inmem)
          for (int k = 0; k < n; k++) isfp(t.cls[k]) ? ws++ : wi++;
        if (!t.inmem && ni + wi <= 6 && ns + ws <= 8) {
          for (int k = 0; k < n; k++) p.r[k] = isfp(t.cls[k]) ? (int8_t)(XMM0 + ns++) : intargs[ni++];
        } else {
          uint32_t al = t.align < 8 ? 8 : t.align > 16 ? 16 : t.align;   // (QBE's, and that of its callers and callees)
          off = (off + al - 1) & ~(al - 1);
          p.off = (int32_t)off;
          off += (t.size + 7) & ~7u;
        }
      }
      out.push_back(p);
    }
    *nfp = ns;
    *stack = off;
    return out;
  }
  // The eightbyte k of an aggregate of T at address A, for a register: a load that reads nothing behind its end.
  int32_t part(const Type &t, const Mem &a, int k, std::vector<MIns> &made) {
    uint32_t n = t.size - 8 * k;
    if (n > 8) n = 8;
    bool fp = isfp(t.cls[k]);
    if (!fp && (n == 3 || n > 4) && n != 8) {   // two loads that overlap
      uint8_t z = n > 4 ? 4 : 2;
      int32_t v = newv(L), lo = newv(L), hi = newv(L), up = newv(L);
      MIns o = make(MAlu, L, v), sh = make(MShift, L, up), a0 = make(MLoad, L, lo), a1 = make(MLoad, L, hi);
      o.alu = AluOr;
      o.tied = o.comm = true;
      o.a = lo;
      o.b = up;
      sh.alu = Shl;
      sh.tied = sh.hasimm = true;
      sh.imm = 8 * (n - z);
      sh.a = hi;
      a0.size = a1.size = z;
      a0.mem = a1.mem = a;
      a0.mem.disp += 8 * k;
      a1.mem.disp += 8 * k + n - z;
      for (const MIns &i : {o, sh, a1, a0}) made.push_back(i);
      return v;
    }
    if (n != 8 && n != 4 && n != 2 && n != 1) throw Refuse{"an aggregate of an odd size in registers"};
    uint8_t c = fp ? (n == 8 ? D : S) : n == 8 ? L : W;
    if (fp && n < 4) throw Refuse{"an aggregate of an odd size in registers"};
    int32_t v = newv(c);
    MIns ld = make(MLoad, c, v);
    ld.size = (uint8_t)n;
    ld.mem = a;
    ld.mem.disp += 8 * k;
    made.push_back(ld);
    return v;
  }

  void call(const Ins &i, bool tail) {
    const CallInfo &c = f.calls[i.aux];
    const Type *rt = c.rettype >= 0 ? &m.types[c.rettype] : nullptr;
    bool hidden = rt && rt->inmem;
    int nfp;
    uint32_t stack;
    std::vector<Place> pl = places(c.args, hidden, &nfp, &stack);
    int32_t idx = (int32_t)mf.calls.size();
    mf.calls.emplace_back();
    MCallInfo ci;
    ci.tail = tail;
    MIns o = make(MCall, i.cls);
    o.call = idx;
    o.clob = CallClobber;
    std::vector<MIns> made, stores;   // (in the order of the reversed code)
    // the result
    if (rt) {
      // (aligned on more than the frame is: the object is within a larger one, and its address is the one that comes back)
      bool wide = hidden && rt->align > 16;
      int32_t slot = wide ? newobj(whole(rt->size) + rt->align, 16) : i.to ? obj[i.to] : newobj(whole(rt->size), rt->align);
      if (wide) {
        if (i.to && need[i.to]) o.d = i.to, o.fd = RAX;
      } else if (i.to && need[i.to]) {
        MIns la = make(MLea, L, i.to);
        la.mem.on = true;
        la.mem.slot = slot;
        push(la);
      }
      if (!hidden) {
        int ni = 0, ns = 0, n = rt->size > 8 ? 2 : 1;
        for (int k = 0; k < n; k++) {
          bool fp = isfp(rt->cls[k]);
          int32_t v = newv(fp ? D : L);
          int8_t r = fp ? (int8_t)(XMM0 + ns++) : (int8_t)(ni++ ? RDX : RAX);
          if (k == 0) o.d = v, o.fd = r;
          else o.d2 = v, o.fd2 = r;
          uint32_t sz = rt->size - 8 * k;
          if (sz != 4 || !fp) sz = 8;
          MIns st = make(MStore, fp ? D : L);
          st.size = (uint8_t)sz;
          st.a = v;
          st.mem.on = true;
          st.mem.slot = slot;
          st.mem.disp = 8 * k;
          push(st);
        }
      } else {
        int32_t v = newv(L);
        MIns la = make(MLea, L, v);
        la.mem.on = true;
        la.mem.slot = slot;
        if (wide) {
          MIns n = make(MAlu, L, v);
          n.alu = AluAnd;
          n.tied = n.hasimm = true;
          n.imm = -(int64_t)rt->align;
          n.a = la.d = newv(L);
          la.mem.disp = rt->align - 1;
          made.push_back(n);
        }
        made.push_back(la);
        ci.uses.emplace_back(v, RDI);
      }
    } else if (i.to && need[i.to]) {
      o.d = i.to;
      o.fd = isfp(i.cls) ? XMM0 : RAX;
    }
    for (size_t k = 0; k < c.args.size(); k++) {
      const Arg &a = c.args[k];
      const Place &p = pl[k];
      if (a.type < 0) {
        if (p.off < 0) {
          ci.uses.emplace_back(use(a.r, a.cls), p.r[0]);
          continue;
        }
        MIns st = make(MStore, a.cls);
        st.size = 8;
        int64_t v;
        if (!isfp(a.cls) && isimm(a.r, a.cls, &v)) st.hasimm = true, st.imm = v;
        else st.a = use(a.r, a.cls), st.size = isfp(a.cls) ? st.sz : 8;
        st.mem.on = true;
        st.mem.out = p.off;
        stores.push_back(st);
        for (MIns &x : pend) stores.push_back(x);
        pend.clear();
        continue;
      }
      const Type &t = m.types[a.type];
      Mem s = address(a.r);
      std::vector<MIns> am;
      am.swap(pend);
      if (p.off < 0) {
        for (int q = 0; q < (t.size > 8 ? 2 : 1); q++) ci.uses.emplace_back(part(t, s, q, made), p.r[q]);
      } else {
        if (t.size > 256) {
          int32_t v = newv(L), w = newv(L);
          MIns o = make(MCopyBig, L), to = make(MLea, L, v), from = make(MLea, L, w);
          o.fa = RDI;
          o.fb = RSI;
          o.imm = t.size;
          o.clob = bit(RDI) | bit(RSI) | bit(RCX);
          o.a = v;
          o.b = w;
          to.mem.on = true;
          to.mem.out = p.off;
          from.mem = s;
          for (const MIns &x : {o, to, from}) stores.push_back(x);
          for (MIns &x : am) stores.push_back(x);
          continue;
        }
        uint32_t off = 0;
        for (uint8_t z : {16, 8, 4, 2, 1})
          while (t.size - off >= z && fits(z)) {
            uint8_t k2 = z == 16 ? X : z == 8 ? L : W;
            int32_t v = newv(k2);
            MIns st = make(MStore, k2), ld = make(MLoad, k2, v);
            st.size = ld.size = z;
            st.a = v;
            st.mem.on = true;
            st.mem.out = p.off + (int32_t)off;
            ld.mem = s;
            ld.mem.disp += off;
            stores.push_back(st);
            stores.push_back(ld);
            off += z;
          }
      }
      for (MIns &x : am) (p.off < 0 ? made : stores).push_back(x);
    }
    if (c.env) ci.uses.emplace_back(use(c.env, L), RAX);   // (QBE's)
    ci.variadic = c.variadic;
    ci.eh = c.eh;
    ci.nfp = nfp;
    if (stack > mf.outsize) mf.outsize = stack;
    if (i.a < 0 && f.con[~i.a].sym >= 0 && f.con[~i.a].v == 0 && !f.con[~i.a].thread) {
      ci.sym = f.con[~i.a].sym;
      ci.plt = f.con[~i.a].ext;
    } else {
      ci.uses.emplace_back(use(i.a, L), R11);
    }
    mf.calls[idx] = std::move(ci);
    mf.hascall = true;
    push(o);
    // (what makes the register arguments comes after the stores of the others, so fewer registers are held)
    flush();
    for (MIns &x : made) push(x);
    for (MIns &x : stores) push(x);
  }

  void instruction(const Ins &i, int32_t p, bool tail) {
    switch (i.op) {
      case Nop: case Cmpxchg0: case Ehptr: case Ehsel: return;
      case Store: return store(i, p);
      case Blit: return blit(i);
      case Call: return call(i, tail);
      case Xadd: {
        MIns o = make(MXadd, i.cls, i.to);
        o.tied = true;
        o.mem = address(i.a);
        o.a = use(i.b, i.cls);
        return out(o);
      }
      case Cmpxchg1: {
        Ins *e = def(i.a);
        if (!e || e->op != Cmpxchg0) throw Refuse{"cmpxchg1 without its cmpxchg0"};
        MIns o = make(MCmpxchg, i.cls, i.to);
        o.fa = RAX;
        o.fd = RAX;
        o.clob = bit(RAX);
        o.a = use(e->b, i.cls);
        o.b = use(i.b, i.cls);
        o.mem = address(e->a);
        return out(o);
      }
    }
    if (i.op != Vastart && i.op != Vload && !need[i.to]) return;
    switch (i.op) {
      case Vastart: {
        Mem a = address(i.a);
        std::vector<MIns> made;
        made.swap(pend);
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
      case Alloc: if (obj[i.to] < 0) {
        MIns o = make(MAlloca, L, i.to);
        if (f.isnum(i.a)) {
          o.hasimm = true;
          o.imm = (f.num(i.a) + 15) & ~15ll;
          return push(o);
        }
        int32_t t = newv(L), u = newv(L);   // (rsp stays a multiple of 16)
        o.a = t;
        push(o);
        MIns n = make(MAlu, L, t), p = make(MAdd, L, u);
        n.alu = AluAnd;
        n.tied = n.hasimm = p.hasimm = true;
        n.imm = -16;
        n.a = u;
        p.imm = 15;
        p.a = use(i.a, L);
        push(n);
        return out(p);
      } else {
        MIns o = make(MLea, L, i.to);
        o.mem.on = true;
        o.mem.slot = obj[i.to];
        return out(o);
      }
      case Add: return isfp(i.cls) ? binary(i, p, AluFadd, true) : add(i, p);
      case Sub: return binary(i, p, isfp(i.cls) ? AluFsub : AluSub, false);
      case Mul: return multiply(i, p);
      case Div: case Rem: case Udiv: case Urem: return divide(i, p);
      case And:
        if (int64_t v; f.isnum(i.b) && ((v = f.num(i.b)) == 0xff || v == 0xffff || (i.cls == L && v == 0xffffffffll))) {
          return extend(i.to, i.a, i.cls, v == 0xff ? 1 : v == 0xffff ? 2 : 4, false);
        }
        return binary(i, p, AluAnd, true);
      case Or: return binary(i, p, AluOr, true);
      case Xor: return binary(i, p, AluXor, true);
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
        if (i.op == Shl && f.isnum(i.b) && f.num(i.b) == 1 && i.to == result) {   // (into the result's register at once)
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
      case Vload:
      case Load: {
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
      case Exts: case Truncd: case Ftosi: case Sitof: return convert(i, p);
      case Ftoui: {
        if (i.cls != W) throw Refuse{"a conversion to an unsigned 64-bit integer"};
        MIns o = make(MCvt, L, i.to);
        o.afp = true;
        o.size = i.acls == D ? 8 : 4;
        o.a = use(i.a, i.acls);
        return out(o);
      }
      case Uitof: {
        if (i.acls != W) throw Refuse{"a conversion of an unsigned 64-bit integer"};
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
        if (i.cc == VConst) {
          int64_t lo = f.num(i.a), hi = f.num(i.b);
          o.op = MImm;
          if (lo || hi) {
            o.op = MLoad;
            o.size = 16;
            o.mem.on = true;
            o.mem.fcon = pool.get(lo, 16, hi);
          }
          return out(o);
        }
        o.a = use(i.a, i.cc == VBcast ? i.acls : (uint8_t)X);
        if (i.cc < VBcast) {
          o.tied = true;
          o.comm = i.cc == VAdd || i.cc == VMul || i.cc == VAnd || i.cc == VOr || i.cc == VXor || i.cc == VEq;
        }
        if (i.b) o.b = use(i.b, X);
        else o.hasimm = true, o.imm = i.aux;
        return out(o);
      }
      case Cast: {
        MIns o = make(MFmov, i.cls, i.to);
        o.afp = isfp(i.acls);
        o.a = use(i.a, i.acls);
        return out(o);
      }
    }
    throw Refuse{"an operation without a selection (" + std::to_string(i.op) + ")"};
  }

  bool tailcall(const Blk &b) {
    if (m.opt.nosib || b.jt != Jret || f.ehtab || allocs || mf.guard || b.ins.empty() || f.rettype >= 0) return false;
    size_t n = b.ins.size();
    while (n && b.ins[n - 1].op == Nop) n--;
    if (!n || b.ins[n - 1].op != Call) return false;
    const Ins &i = b.ins[n - 1];
    const CallInfo &c = f.calls[i.aux];
    if (c.rettype >= 0) return false;
    if (b.jarg ? b.jarg != i.to || (isfp(i.cls) ? i.cls != f.ret : isfp(f.ret)) : i.to && need[i.to]) return false;
    int nfp;
    uint32_t stack;
    places(c.args, false, &nfp, &stack);
    return stack == 0;
  }

  bool returnstwice(Ref r) {
    if (r >= 0 || f.con[~r].sym < 0) return false;
    std::string_view s = m.syms[f.con[~r].sym];
    if (s.size() > 1 && s[0] == '"') s = s.substr(1, s.size() - 2);
    for (const char *n : {"setjmp", "_setjmp", "sigsetjmp", "__sigsetjmp", "savectx", "vfork", "getcontext", "__pathb_bsetjmp"})
      if (s == n) return true;
    return false;
  }
  int32_t over = -1;   // the variadic arguments on the caller's stack

  void run() {
    // the frame objects
    size_t nb = f.order.size();
    std::vector<int32_t> pos(f.blk.size(), -1);
    for (size_t k = 0; k < nb; k++) pos[f.order[k]] = (int32_t)k;
    ver.resize(f.blk.size());
    std::vector<char> once(f.blk.size(), 0);   // blocks that run once at most: the entry and what only it leads to
    for (int32_t b : f.order) {
      once[b] = b == 0 || (f.blk[b].pred.size() == 1 && once[f.blk[b].pred[0]]);
      std::vector<Ins> &v = f.blk[b].ins;
      int32_t n = 0;
      ver[b].resize(v.size() + 1);
      for (size_t k = 0; k < v.size(); k++) {
        const Ins &i = v[k];
        ver[b][k] = n;
        switch (i.op) {
          case Store: case Blit: case Xadd: case Cmpxchg0: case Cmpxchg1: case Vastart: n++; break;
          case Call:
            n++;
            mf.twice = mf.twice || returnstwice(i.a);
            if (int32_t t = f.calls[i.aux].rettype; t >= 0 && i.to) {
              allocs = true;
              if (!m.types[t].inmem || m.types[t].align <= 16) obj[i.to] = newobj(whole(m.types[t].size), m.types[t].align);
            }
            break;
          case Alloc:
            allocs = true;
            if (f.isnum(i.a) && (f.num(i.a) < 0 || f.num(i.a) > 0x7fff0000)) throw Refuse{"an object of that size"};
            if (!once[b] || !f.isnum(i.a)) {
              mf.dynamic = true;
              f.leaf = false;
              break;
            }
            obj[i.to] = newobj((uint32_t)f.num(i.a), i.size);
            mf.objs[obj[i.to]].alloc = true;
            break;
        }
      }
      ver[b][v.size()] = n;
    }
    const Type *rt = f.rettype >= 0 ? &m.types[f.rettype] : nullptr;
    int nfp;
    uint32_t stack;
    std::vector<Param> ps;
    Ref env = 0;
    for (Param &p : f.params)
      if (p.env) env = p.r;
      else ps.push_back(p);
    std::vector<Place> pl = places(ps, rt && rt->inmem, &nfp, &stack);
    mf.nofp = m.opt.nofp;
    mf.guard = m.opt.guard == 2 || (m.opt.guard && allocs);
    if (m.opt.guard) {
      for (const Param &p : f.params) mf.guard = mf.guard || (p.type >= 0 && !m.types[p.type].inmem);
      for (const CallInfo &c : f.calls) mf.guard = mf.guard || c.rettype >= 0;
    }
    if (mf.guard || mf.nofp) f.leaf = false;   // (an exchange of slots uses the stack: they are relative to rbp)
    if (f.variadic && !f.leaf) {
      mf.vafp = nfp;
      mf.vaint = rt && rt->inmem;
      for (const Place &p : pl)
        for (int8_t g : p.r) mf.vaint += g != NoReg && g < 16;
      mf.vaobj = newobj(176, 16);
      over = newobj(8, 8);
      mf.objs[over].incoming = true;
      mf.objs[over].off = (int32_t)stack;
    }
    if (rt && rt->inmem) mf.params.emplace_back(sret = newv(L), RDI);
    std::vector<MIns> entry;
    for (size_t k = 0; k < ps.size(); k++) {
      if (ps[k].type < 0) continue;
      const Type &t = m.types[ps[k].type];
      allocs = true;
      // (an object of whole eightbytes: they are stored whole)
      int32_t o = obj[ps[k].r] = newobj(whole(t.size), t.align > 16 ? 16 : t.align);
      if (pl[k].off >= 0) {
        mf.objs[o].incoming = true;
        mf.objs[o].off = pl[k].off;
        continue;
      }
      for (int q = 0; q < (t.size > 8 ? 2 : 1); q++) {
        bool fp = isfp(t.cls[q]);
        int32_t v = newv(fp ? D : L);
        mf.params.emplace_back(v, pl[k].r[q]);
        MIns st = make(MStore, fp ? D : L);
        st.size = 8;
        st.a = v;
        st.mem.on = true;
        st.mem.slot = o;
        st.mem.disp = 8 * q;
        entry.push_back(st);
      }
    }

    mf.blk.resize(nb);
    for (size_t k = 0; k < nb; k++) {
      const Blk &b = f.blk[f.order[k]];
      MBlk &q = mf.blk[k];
      q.jt = b.jt;
      if (b.s1 >= 0) q.s1 = pos[b.s1];
      if (b.s2 >= 0) q.s2 = pos[b.s2];
      if (b.eh >= 0) q.eh = pos[b.eh];
      q.pad = b.pad;
      for (int32_t t : b.tab) q.tab.push_back(pos[t]);
      for (int32_t t : b.pred) q.pred.push_back(pos[t]);
      q.depth = b.depth;
      q.loop = b.loop >= 0 ? pos[b.loop] : -1;
      q.cold = b.cold;
    }
    for (size_t k = nb; k-- > 0;) {
      cb = f.order[k];
      Blk &b = f.blk[cb];
      cur = &mf.blk[k];
      int32_t end = (int32_t)b.ins.size();
      // what the phis of the blocks behind it read
      b.succs([&](int32_t s) {
        for (const Phi &p : f.blk[s].phi)
          for (size_t a = 0; a < p.blk.size(); a++)
            if (p.blk[a] == cb && p.arg[a] > 0) need[p.arg[a]] = 1;
      });
      result = b.jt == Jret && b.jarg > 0 ? b.jarg : 0;
      bool tail = tailcall(b);
      loc = cur->loc = b.loc;
      cur->tail = tail;
      if (tail) {
      } else if (b.jt == Jret) {
        int32_t idx = (int32_t)mf.calls.size();
        MIns o = make(MRet, W);
        o.call = idx;
        mf.calls.emplace_back();
        MCallInfo ci;
        std::vector<MIns> made;
        if (rt && b.jarg) {
          if (rt->inmem) {
            ci.uses.emplace_back(sret, RAX);
          } else {
            Mem a = address(b.jarg);
            std::vector<MIns> am;
            am.swap(pend);
            int ni = 0, ns = 0;
            for (int q = 0; q < (rt->size > 8 ? 2 : 1); q++) {
              int8_t r = isfp(rt->cls[q]) ? (int8_t)(XMM0 + ns++) : (int8_t)(ni++ ? RDX : RAX);
              ci.uses.emplace_back(part(*rt, a, q, made), r);
            }
            for (MIns &x : am) made.push_back(x);
          }
        } else if (b.jarg && f.ret != None) {
          ci.uses.emplace_back(use(b.jarg, f.ret), isfp(f.ret) ? XMM0 : RAX);
        }
        mf.calls[idx] = std::move(ci);
        push(o);
        flush();
        for (MIns &x : made) push(x);
        if (rt && b.jarg && rt->inmem) {
          Ins c;
          c.a = b.jarg;
          c.aux = (int32_t)rt->size;
          hidden_blit(c);
        }
      } else if (b.jt == Jnz) {
        uint8_t cc = condition(b.jarg, end);
        cur->cc = cc;
      } else if (b.jt == Jtab) {
        cur->jreg = newv(L);
        extend(cur->jreg, b.jarg, L, 4, false);
      }
      for (int32_t p = end; p-- > 0;) {
        loc = b.ins[p].loc;
        if (b.ins[p].op == Select) {
          p = selects(b, p);
          continue;
        }
        instruction(b.ins[p], p, tail && last(b) == p);
      }
      if (b.pad >= 0) {
        MIns o = make(MEh, L);
        for (const Ins &i : b.ins) {
          if (i.op == Ehptr && need[i.to]) o.d = i.to, o.fd = RAX;
          if (i.op == Ehsel && need[i.to]) o.d2 = i.to, o.fd2 = RDX;
        }
        if (!o.d) o.d = o.d2, o.fd = o.fd2, o.d2 = 0, o.fd2 = NoReg;
        if (o.d) push(o);
      }
      if (k == 0) {
        loc = 0;
        for (MIns &x : entry) push(x);
        if (env && need[env]) mf.params.emplace_back(env, RAX);
        for (size_t q = 0; q < ps.size(); q++) {
          if (ps[q].type >= 0) {
            if (need[ps[q].r]) {
              MIns o = make(MLea, L, ps[q].r);
              o.mem.on = true;
              o.mem.slot = obj[ps[q].r];
              push(o);
            }
          } else if (pl[q].off < 0) {
            if (need[ps[q].r]) mf.params.emplace_back(ps[q].r, pl[q].r[0]);
          } else if (need[ps[q].r]) {
            int32_t o = newobj(8, 8);
            mf.objs[o].incoming = true;
            mf.objs[o].off = pl[q].off;
            mf.home[ps[q].r] = o;
          }
        }
      }
      std::reverse(cur->ins.begin(), cur->ins.end());
    }
    for (size_t k = 0; k < nb; k++) {
      const Blk &b = f.blk[f.order[k]];
      for (const Phi &p : b.phi) {
        if (!need[p.to]) continue;
        MPhi q;
        q.d = p.to;
        for (int32_t from : b.pred)
          for (size_t a = 0; a < p.blk.size(); a++)
            if (p.blk[a] == from) {
              MPhiArg x;
              if (p.arg[a] > 0) x.v = p.arg[a];
              else {
                x.con = f.con[~p.arg[a]];
                int64_t bits = p.cls == S ? (int64_t)(uint32_t)x.con.v : x.con.v;
                if (isfp(p.cls) && x.con.sym < 0 && bits) x.fcon = pool.get(bits, p.cls == S ? 4 : 8);
              }
              q.arg.push_back(x);
              break;
            }
        mf.blk[k].phi.push_back(std::move(q));
      }
    }
  }
  static int32_t last(const Blk &b) {
    size_t n = b.ins.size();
    while (n && b.ins[n - 1].op == Nop) n--;
    return (int32_t)n - 1;
  }
  void hidden_blit(const Ins &c) {
    // (the hidden pointer is a register of the selection's own, not a temporary of the function)
    if (c.aux > 256) {
      MIns o = make(MCopyBig, L);
      o.fa = RDI;
      o.fb = RSI;
      o.imm = c.aux;
      o.clob = bit(RDI) | bit(RSI) | bit(RCX);
      o.a = sret;
      o.b = use(c.a, L);
      return out(o);
    }
    Mem s = address(c.a), d;
    d.on = true;
    d.base = sret;
    std::vector<MIns> made;
    made.swap(pend);
    std::vector<std::pair<int32_t, uint8_t>> parts;
    int32_t o = 0;
    for (uint8_t z : {16, 8, 4, 2, 1})
      while (c.aux - o >= z && fits(z)) parts.emplace_back(o, z), o += z;
    for (size_t k = parts.size(); k-- > 0;) {
      uint8_t q = parts[k].second == 16 ? X : parts[k].second == 8 ? L : W;
      int32_t v = newv(q);
      MIns st = make(MStore, q), ld = make(MLoad, q, v);
      st.size = ld.size = parts[k].second;
      st.a = v;
      st.mem = d;
      ld.mem = s;
      st.mem.disp += parts[k].first;
      ld.mem.disp += parts[k].first;
      push(st);
      push(ld);
    }
    pend.swap(made);
    flush();
  }
};

}  // namespace

MFn select(Module &m, Fn &f, Pool &pool) {
  Sel s(m, f, pool);
  s.run();
  s.mf.locals = s.mf.objs.size();
  return std::move(s.mf);
}

}  // namespace cg
