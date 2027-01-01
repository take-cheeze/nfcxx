// The instruction selection's part for every target: the operands, the calling convention's shape, and the walk over the blocks, each from
// its end, so that an instruction is known to be needed (and how) before it is reached. What an operand is made of goes into the
// instruction that reads it where the machine can: x64-isel.cpp and a64-isel.cpp have what that is.
#pragma once
#include <algorithm>
#include <memory>

#include "ir.h"

namespace cg {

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

  Sel(Module &mod, Fn &fn, Pool &p, const Machine *mc) : m(mod), f(fn), pool(p), word(mc->word) {
    mf.f = &fn;
    mf.mc = mc;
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
  uint32_t whole(uint32_t size) const { return size ? (size + word - 1) & ~(word - 1) : word; }
  const uint32_t word;              // the bytes of a register, and of a place on the stack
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
    i.sz = c == L || c == D ? 8 : c == X ? 16 : c == Y ? 32 : c == Z ? 64 : 4;
    i.fp = isfp(c);
    i.d = d;
    return i;
  }

  void constant(int32_t v, const Con &c, uint8_t k) {
    MIns i = make(MImm, k, v);
    if (c.sym >= 0) {
      if (isfp(k)) throw Error{"a symbol as a float"};
      i.sz = 8;
      if (c.thread) i.op = MTls;
      else i.op = MLea;
      i.mem.on = true;
      i.mem.sym = c.sym;
      i.mem.disp = c.v;
      i.mem.thread = c.ext;   // (MTls: initial exec)
    } else if (isfp(k)) {
      int64_t v2 = k == S ? (int64_t)(uint32_t)c.v : c.v;
      if (v2 && fpimm(v2, k)) i.imm = v2;
      else if (v2) {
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
      if (isfp(mf.cls[r]) != isfp(k)) throw Error{"an operand of another class"};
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

  bool foldable(Ref r, const Ins *d) {
    const Tmp &t = f.tmp[r];
    if (need[r] && !f.isnum(d->b)) return false;   // (it is in a register anyway)
    if (t.blk == cb) return true;
    return t.nuse == 1 && f.blk[t.blk].depth == f.blk[cb].depth;
  }
  // Adds r * scale to the address; false (and the address unchanged) when it has no room. low: only the low 32 bits matter.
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

  // ---- what a target has of its own

  // An aggregate, or a number, in registers: each with its bytes of the memory; or on the stack; or (ptr) in memory of the caller's, whose
  // address is then what is passed.
  struct Part {
    int8_t r;
    uint8_t cls;
    uint32_t off, size;
  };
  struct Place {
    Part p[4];             // (in no register, with off: that part is on the stack)
    int n = 0;
    int32_t off = -1;
    uint32_t rest = 0;     // csky: from this byte on it is on the stack, what is before in registers
    uint8_t size = 8;      // on the stack, of a number
    bool ptr = false;
    void add(int r, uint8_t c, uint32_t o, uint32_t s) { p[n++] = {(int8_t)r, c, o, s}; }
  };
  struct Taken {           // by all the arguments: registers of each kind, bytes of the stack
    int ni = 0, ns = 0;
    uint32_t stack = 0;
    bool hidden = false;   // the address of the result is the first of the stack
  };
  struct Regs {
    int8_t ret, fret, sret, env, eh[2], copy[2];   // copy: the operands of MCopyBig
    RegSet copyclob;
    bool sretback;         // the address of a result in memory comes back in ret
    uint32_t vasize;       // of the registers of the variadic arguments
    bool vabelow;          // which are right below the ones on the stack
    uint32_t shadow = 0;   // Windows: room for the four registers below the arguments on the stack, which are counted together
    int8_t high = RDX;     // of the high half of a long
  };
  struct ArgType {
    uint8_t first;         // the class
    int32_t second;        // the type (Module::types), or -1
    int8_t narrow;         // Arg::narrow
    bool pair;             // Arg::pair
  };
  using ArgTypes = std::vector<ArgType>;
  const Regs *rg = nullptr;
  int32_t named = INT32_MAX;   // of the arguments of places(): how many are not variadic
  virtual std::vector<Place> places(const ArgTypes &args, bool hidden, Taken *t) = 0;
  virtual Place result(const Type &t) = 0;
  virtual bool inmem(const Type &t) const = 0;
  virtual Mem address(Ref r, int size) = 0;   // for an access of SIZE bytes; 0: for several, at offsets from it
  virtual void store(const Ins &i, int32_t p) = 0;
  virtual uint8_t condition(Ref r, int32_t p) = 0;   // emits what tells whether R is 0; returns the condition for not
  virtual void operation(const Ins &i, int32_t p) = 0;
  virtual void select1(MIns &o, const Ins &i) = 0;    // the operands of a conditional move
  // the instructions that copy N bytes, in the reversed code's order
  virtual void copy(const Mem &d, const Mem &s, uint32_t n, std::vector<MIns> &to, bool up) = 0;
  virtual bool immstore(int64_t v) const = 0;
  virtual bool fpimm(int64_t, uint8_t) const { return false; }   // is this float in reach of an instruction?
  virtual ~Sel() = default;

  // The conditional moves that end at P and have one condition; returns the first one's place.
  virtual int32_t selects(const Blk &b, int32_t p) {
    size_t from = cur->ins.size();
    int32_t c = b.ins[p].aux;
    for (;; p--) {
      const Ins &i = b.ins[p];
      if (need[i.to]) {
        MIns o = make(MCmov, i.cls, i.to);
        select1(o, i);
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
  void extend(int32_t to, Ref a, uint8_t cls, uint8_t size, bool sign) {
    MIns o = make(MExt, cls, to);
    o.size = size;
    o.sign = sign;
    o.a = use(a, W);
    out(o);
  }
  int32_t returned = 0;   // the value that the block returns
  void shift(int32_t to, Ref a, uint8_t cls, uint8_t op, int64_t n) {
    MIns o = make(MShift, cls, to);
    o.alu = op;
    o.tied = mf.mc->amode;
    o.amem = mf.mc->amode;
    o.hasimm = true;
    o.imm = n & (cls == W ? 31 : 63);
    o.a = use(a, cls);
    out(o);
  }
  int32_t most = 256;     // bytes that are copied one register at a time
  uint32_t aligned = 1;   // csky: what the memory of a copy, or of an aggregate, is aligned on
  bool parts = false;     // the memory of a copy is read as it was stored, at most 8 bytes at a time (Arg::parts)
  bool fits(uint8_t z) const { return z <= word || (z == 16 && !mf.nofp && !parts); }   // a copy in parts of so many bytes
  MIns copybig(int32_t to, int32_t from, int64_t n) {
    MIns o = make(MCopyBig, L);
    o.fa = rg->copy[0];
    o.fb = rg->copy[1];
    o.imm = n;
    o.clob = rg->copyclob;
    o.a = to;
    o.b = from;
    return o;
  }
  // to: the memory's address in a register of the selection's own, or 0: the instruction has it
  void blit(const Ins &i, int32_t to = 0) {
    int32_t n = i.aux;
    if (n <= 0) return;
    if (n > most) {
      int32_t d = to ? to : use(i.b, L);
      return out(copybig(d, use(i.a, L), n));
    }
    Mem d, s;
    if (to) s = address(i.a, 0), d.on = true, d.base = to;
    else d = address(i.b, 0), s = address(i.a, 0);
    std::vector<MIns> made, moves;
    made.swap(pend);
    aligned = i.size ? i.size : 1;
    parts = i.sign;
    copy(d, s, (uint32_t)n, moves, false);
    parts = false;
    for (const MIns &x : moves) push(x);
    pend.swap(made);
    flush();
  }
  // The part P of an aggregate at address A, for a register: a load that reads nothing behind its end.
  int32_t part(const Mem &a, const Part &p, std::vector<MIns> &made) {
    uint32_t n = p.size;
    bool fp = isfp(p.cls);
    if (p.cls == X) {
      MIns ld = make(MLoad, X, newv(X));
      ld.size = 16;
      ld.mem = a;
      made.push_back(ld);
      return ld.d;
    }
    if (!fp && ((mf.mc->arch == R64 && (n == 3 || n > 4) && n != 8) || (word == 4 && mf.mc->arch != X64))) {   // (no unaligned loads: of 4, 2 and 1)
      int32_t v = 0;
      std::vector<MIns> seq;
      for (uint32_t at = 0; at < n;) {
        uint8_t z = n - at >= 4 ? 4 : n - at >= 2 ? 2 : 1;
        if (word == 4 && z > aligned) z = (uint8_t)aligned;
        MIns ld = make(MLoad, L, newv(L));
        ld.size = z;
        ld.mem = a;
        ld.mem.disp += p.off + at;
        seq.push_back(ld);
        int32_t x = ld.d;
        if (at) {
          MIns sh = make(MShift, L, newv(L)), o = make(MAlu, L, newv(L));
          sh.alu = Shl;
          sh.hasimm = true;
          sh.imm = 8 * at;
          sh.a = x;
          o.alu = AluOr;
          o.a = v;
          o.b = sh.d;
          seq.push_back(sh);
          seq.push_back(o);
          x = o.d;
        }
        v = x;
        at += z;
      }
      made.insert(made.end(), seq.rbegin(), seq.rend());
      return v;
    }
    if (!fp && (n == 3 || n > 4) && n != 8) {   // two loads that overlap
      uint8_t z = n > 4 ? 4 : 2;
      int32_t v = newv(L), lo = newv(L), hi = newv(L), up = newv(L);
      MIns o = make(MAlu, L, v), sh = make(MShift, L, up), a0 = make(MLoad, L, lo), a1 = make(MLoad, L, hi);
      o.alu = AluOr;
      o.tied = mf.mc->amode;
      o.comm = true;
      o.a = lo;
      o.b = up;
      sh.alu = Shl;
      sh.tied = mf.mc->amode;
      sh.hasimm = true;
      sh.imm = 8 * (n - z);
      sh.a = hi;
      a0.size = a1.size = z;
      a0.mem = a1.mem = a;
      a0.mem.disp += p.off;
      a1.mem.disp += p.off + n - z;
      for (const MIns &i : {o, sh, a1, a0}) made.push_back(i);
      return v;
    }
    if (n != 8 && n != 4 && n != 2 && n != 1) throw Error{"an aggregate of an odd size in registers"};
    uint8_t c = fp ? (n == 8 ? D : S) : n == 8 ? L : W;
    if (fp && n < 4) throw Error{"an aggregate of an odd size in registers"};
    int32_t v = newv(c);
    MIns ld = make(MLoad, c, v);
    ld.size = (uint8_t)n;
    ld.mem = a;
    ld.mem.disp += p.off;
    made.push_back(ld);
    return v;
  }

  // a64, r64: xadd, cmpxchg1 and the atomic loads and stores, at an address without an offset
  void atomic(const Ins &i) {
    const Ins *e = i.op == Cmpxchg1 ? def(i.a) : &i;
    if (!e || (i.op == Cmpxchg1 && e->op != Cmpxchg0)) throw Error{"a cmpxchg1 whose first operand is no cmpxchg0"};
    MIns o = make(i.op == Xadd ? MXadd : MCmpxchg, i.cls, i.to);
    if (i.op == Xadd) o.cc = (uint8_t)i.aux, o.size = i.size;
    if (e->b) o.a = use(e->b, i.cls);
    if (i.op == Cmpxchg1) o.b = use(i.b, i.cls);
    o.mem.on = true;
    o.mem.base = use(e->a, L);
    if (o.d && !need[o.d] && !o.cc && !m.opt.apple) o.d = 0;   // (ldaddal to xzr would acquire nothing)
    out(o);
  }
  // csky: N bytes, by a call when they are many
  void move(const Mem &d, const Mem &s, uint32_t n, std::vector<MIns> &to) {
    if (n <= (uint32_t)most) return copy(d, s, n, to, true);
    int32_t v = newv(L), w = newv(L);
    MIns lt = make(MLea, L, v), from = make(MLea, L, w);
    lt.mem = d;
    from.mem = s;
    for (const MIns &x : {copybig(v, w, n), lt, from}) to.push_back(x);
  }
  void rest(Mem s, const Place &p, uint32_t size, std::vector<MIns> &to) {
    Mem d;
    d.on = true;
    d.out = p.off;
    s.disp += p.rest;
    move(d, s, size - p.rest, to);
  }

  void call(const Ins &i, bool tail) {
    const CallInfo &c = f.calls[i.aux];
    const Type *rt = c.rettype >= 0 ? &m.types[c.rettype] : nullptr;
    bool hidden = rt && inmem(*rt), two = mf.mc->amode;
    Taken tk;
    ArgTypes at;
    for (const Arg &a : c.args) at.push_back({a.cls, a.type, a.narrow, a.pair});
    if (c.variadic) named = c.named;
    std::vector<Place> pl = places(at, hidden, &tk);
    named = INT32_MAX;
    int32_t idx = (int32_t)mf.calls.size();
    mf.calls.emplace_back();
    MCallInfo ci;
    ci.tail = tail;
    MIns o = make(MCall, i.cls);
    o.call = idx;
    o.clob = mf.mc->clobber();
    std::vector<MIns> made, stores;   // (in the order of the reversed code)
    // the result
    if (rt) {
      // (aligned on more than the frame is: the object is within a larger one)
      bool wide = hidden && rt->align > 16;
      int32_t slot = wide ? newobj(whole(rt->size) + rt->align, 16) : i.to ? obj[i.to] : newobj(whole(rt->size), rt->align);
      auto where = [&](int32_t v, auto put) {   // its address
        MIns la = make(MLea, L, v);
        la.mem.on = true;
        la.mem.slot = slot;
        if (wide) {
          MIns n = make(MAlu, L, v);
          n.alu = AluAnd;
          n.tied = two;
          n.hasimm = true;
          n.imm = -(int64_t)rt->align;
          n.a = la.d = newv(L);
          la.mem.disp = rt->align - 1;
          put(n);
        }
        put(la);
      };
      if (i.to && need[i.to]) {
        if (wide && rg->sretback) o.d = i.to, o.fd = rg->ret;
        else where(i.to, [&](const MIns &x) { push(x); });
      }
      if (!hidden) {
        Place rp = result(*rt);
        for (int k = 0; k < rp.n; k++) {
          bool fp = isfp(rp.p[k].cls);
          uint32_t sz = word == 4 ? fp && rp.p[k].size == 8 ? 8 : 4 : rp.p[k].cls == W || (fp && rp.p[k].size == 4) ? rp.p[k].size : 8;   // (ilp32d: a double of a structure)
          if (!two) {   // (up to four of them, more than an instruction here defines: they are stored behind the call)
            ci.into.push_back({rp.p[k].r, slot, (int32_t)rp.p[k].off, (uint8_t)sz});
            continue;
          }
          uint8_t c = rp.p[k].cls == X ? X : fp ? D : L;
          int32_t v = newv(c);
          if (k == 0) o.d = v, o.fd = rp.p[k].r;
          else o.d2 = v, o.fd2 = rp.p[k].r;
          MIns st = make(MStore, c);
          st.size = c == X ? 16 : (uint8_t)sz;
          st.a = v;
          st.mem.on = true;
          st.mem.slot = slot;
          st.mem.disp = rp.p[k].off;
          push(st);
        }
      } else {
        int32_t v = newv(L);
        if (tk.hidden) {
          MIns st = make(MStore, L);
          st.size = 8;
          st.a = v;
          st.mem.on = true;
          st.mem.out = 0;
          stores.push_back(st);
          where(v, [&](const MIns &x) { stores.push_back(x); });
          ci.pop = !m.opt.regparm;
        } else {
          where(v, [&](const MIns &x) { made.push_back(x); });
          ci.uses.emplace_back(v, rg->sret);
        }
      }
    } else if (i.to && need[i.to]) {
      o.d = i.to;
      o.fd = isfp(i.cls) ? rg->fret : rg->ret;
    }
    if (i.to && i.to == upper.first) {   // (ia32: a long)
      (o.d ? o.d2 : o.d) = upper.second;
      (o.d2 ? o.fd2 : o.fd) = rg->high;
    }
    for (size_t k = 0; k < c.args.size(); k++) {
      const Arg &a = c.args[k];
      const Place &p = pl[k];
      if (a.type < 0) {
        if (p.off < 0 && isfp(a.cls) && !isfreg(p.p[0].r)) {   // (a float in a general register)
          uint8_t ic = a.cls == S ? W : L;
          if (f.isnum(a.r)) {
            ci.uses.emplace_back(use(f.number(ic == W ? (int64_t)(int32_t)f.num(a.r) : f.num(a.r)), ic), p.p[0].r);
            continue;
          }
          MIns mv = make(MFmov, ic, newv(ic));
          mv.afp = true;
          mv.a = use(a.r, a.cls);
          made.push_back(mv);
          ci.uses.emplace_back(mv.d, p.p[0].r);
          continue;
        }
        if (p.off < 0) {
          ci.uses.emplace_back(use(a.r, a.cls), p.p[0].r);
          if (p.n < 2) continue;   // (Windows: a float in both of its registers)
          if (f.isnum(a.r)) ci.uses.emplace_back(use(f.number(f.num(a.r)), L), p.p[1].r);
          else {
            MIns mv = make(MFmov, L, newv(L));
            mv.afp = true;
            mv.a = use(a.r, a.cls);
            made.push_back(mv);
            ci.uses.emplace_back(mv.d, p.p[1].r);
          }
          continue;
        }
        MIns st = make(MStore, a.cls);
        st.size = 8;
        int64_t v;
        if (!isfp(a.cls) && isimm(a.r, a.cls, &v) && immstore(v)) st.hasimm = true, st.imm = v;
        else st.a = use(a.r, a.cls), st.size = isfp(a.cls) ? st.sz : 8;
        st.size = std::min(st.size, p.size);
        st.mem.on = true;
        st.mem.out = p.off;
        stores.push_back(st);
        for (MIns &x : pend) stores.push_back(x);
        pend.clear();
        continue;
      }
      const Type &t = m.types[a.type];
      Mem s = address(a.r, 0);
      std::vector<MIns> am;
      am.swap(pend);
      aligned = t.align;
      if (p.rest) {
        for (int q = 0; q < p.n; q++) ci.uses.emplace_back(part(s, p.p[q], made), p.p[q].r);
        rest(s, p, t.size, stores);
        for (const MIns &x : am) stores.push_back(x);
        continue;
      }
      if ((p.off < 0 || p.n) && !p.ptr) {
        for (int q = 0; q < p.n; q++) {
          if (p.p[q].r != NoReg) {
            ci.uses.emplace_back(part(s, p.p[q], made), p.p[q].r);
            continue;
          }
          MIns st = make(MStore, L);
          size_t k0 = stores.size();
          stores.emplace_back();
          st.size = 8;
          st.a = part(s, p.p[q], stores);
          st.mem.on = true;
          st.mem.out = p.off;
          stores[k0] = st;
        }
        for (MIns &x : am) (p.off < 0 ? made : stores).push_back(x);   // (the stores are before the rest)
        continue;
      }
      Mem to;
      to.on = true;
      to.out = p.off;
      if (p.ptr) {   // the callee may write to it: a copy
        int32_t v = newv(L);
        MIns la = make(MLea, L, v);
        la.mem.on = true;
        la.mem.slot = to.slot = newobj(whole(t.size), rg->shadow && t.size >= 16 ? 16 : t.align);
        to.out = -1;
        if (p.off >= 0) {
          MIns st = make(MStore, L);
          st.size = 8;
          st.a = v;
          st.mem.on = true;
          st.mem.out = p.off;
          stores.push_back(st);
          stores.push_back(la);
        } else {
          ci.uses.emplace_back(v, p.p[0].r);
          made.push_back(la);
        }
      }
      if (t.size > (uint32_t)most) {
        int32_t v = newv(L), w = newv(L);
        MIns lt = make(MLea, L, v), from = make(MLea, L, w);
        lt.mem = to;
        from.mem = s;
        for (const MIns &x : {copybig(v, w, t.size), lt, from}) stores.push_back(x);
      } else {
        parts = a.parts;
        copy(to, s, t.size, stores, true);
        parts = false;
      }
      for (MIns &x : am) stores.push_back(x);
    }
    if (c.env) ci.uses.emplace_back(use(c.env, L), rg->env);   // (QBE's)
    ci.variadic = c.variadic;
    ci.eh = c.eh;
    ci.nfp = tk.ns;
    if (tk.stack > mf.outsize) mf.outsize = tk.stack;
    if (i.a < 0 && f.con[~i.a].sym >= 0 && f.con[~i.a].v == 0 && !f.con[~i.a].thread) {
      ci.sym = f.con[~i.a].sym;
      ci.plt = f.con[~i.a].ext;
    } else if ((mf.mc->arch == CK || mf.mc->arch == MP) && !c.env)
      ci.uses.emplace_back(use(i.a, L), rg->env);
    else if (word == 4 && mf.mc->arch == X64)
      o.a = use(i.a, L), o.amem = true;
    else
      ci.uses.emplace_back(use(i.a, L), mf.mc->itmp);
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
      case Nop: case Cmpxchg0: case Ehptr: case Ehsel: case Rethi: return;
      case Copy: {
        if (!need[i.to]) return;
        if (i.a < 0) {
          const Con &c = f.con[~i.a];
          if (c.sym >= 0 && !c.thread) {
            MIns o = make(MLea, L, i.to);
            o.mem.on = true;
            o.mem.sym = c.sym;
            o.mem.disp = c.v;
            o.mem.thread = c.ext;
            return out(o);
          }
        }
        MIns o = make(MMov, i.cls, i.to);
        o.a = use(i.a, i.cls);
        return out(o);
      }
      case Callhi:
        if (need[i.to]) upper = {i.a, i.to};
        return;
      case Store: return store(i, p);
      case Blit: return blit(i);
      case Call: return call(i, tail);
      case Alloc:
        if (!need[i.to]) return;
        if (obj[i.to] < 0) return alloca(i);
        MIns o = make(MLea, L, i.to);
        o.mem.on = true;
        o.mem.slot = obj[i.to];
        return out(o);
    }
    if (i.op == Vastart || i.op == Maskstore || i.op == Vload || i.op == Xadd || i.op == Cmpxchg1 || need[i.to]) operation(i, p);
  }
  void alloca(const Ins &i) {
    const int64_t unit = mf.mc->arch == CK ? 4 : mf.mc->arch == MP ? 8 : 16;
    MIns o = make(MAlloca, L, i.to);
    if (rg->shadow) o.clob = bit(RAX);   // (the size is there for the function that touches the pages)
    if (f.isnum(i.a) && i32(f.num(i.a) + unit)) {
      o.hasimm = true;
      o.imm = (f.num(i.a) + unit - 1) & -unit;
      return push(o);
    }
    int32_t t = newv(L), u = newv(L);   // (the stack pointer stays a multiple of it)
    if (rg->shadow) o.fa = RAX;
    o.a = t;
    push(o);
    MIns n = make(MAlu, L, t), p = make(MAdd, L, u);
    n.alu = AluAnd;
    n.tied = mf.mc->amode;
    n.hasimm = p.hasimm = true;
    n.imm = -unit;
    n.a = u;
    p.imm = unit - 1;
    p.a = use(i.a, L);
    push(n);
    out(p);
  }

  bool tailcall(const Blk &b) {
    if (m.opt.nosib || b.jt != Jret || f.ehtab || allocs || mf.guard || b.ins.empty() || f.rettype >= 0) return false;
    size_t n = b.ins.size();
    while (n && b.ins[n - 1].op == Nop) n--;
    if (!n || b.ins[n - 1].op != Call) return false;
    const Ins &i = b.ins[n - 1];
    const CallInfo &c = f.calls[i.aux];
    if (c.rettype >= 0 || (word == 4 && (i.a >= 0 || f.con[~i.a].sym < 0))) return false;   // (ia32: no register is left for the address)
    if (i.a < 0 && f.con[~i.a].sym >= 0)   // (they read this frame)
      if (const std::string &s = m.syms[f.con[~i.a].sym]; s == "__pathb_retaddr" || s == "__pathb_frameaddr") return false;
    if (b.jarg ? b.jarg != i.to || (isfp(i.cls) ? i.cls != f.ret : isfp(f.ret)) : i.to && need[i.to]) return false;
    Taken tk;
    ArgTypes at;
    for (const Arg &a : c.args) at.push_back({a.cls, a.type, a.narrow, a.pair});
    if (c.variadic) named = c.named;
    std::vector<Place> pl = places(at, false, &tk);
    named = INT32_MAX;
    for (const Place &p : pl)
      if (p.ptr) return false;   // (it is in this frame)
    return tk.stack == rg->shadow;
  }

  std::pair<Ref, Ref> upper{0, 0};   // ia32: a call whose result's high half is needed, and that half
  int32_t over = -1;   // the variadic arguments on the caller's stack

  void run() {
    // the frame objects
    size_t nb = f.order.size();
    std::vector<int32_t> pos(f.blk.size(), -1);
    for (size_t k = 0; k < nb; k++) pos[f.order[k]] = (int32_t)k;
    ver.resize(f.blk.size());
    int64_t fixed = 0;                         // the size of the frame's allocs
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
          case Store: case Maskstore: case Blit: case Xadd: case Cmpxchg0: case Cmpxchg1: case Vastart: n++; break;
          case Call:
            n++;
            mf.twice = mf.twice || returnstwice(m, f, i.a);
            if (int32_t t = f.calls[i.aux].rettype; t >= 0 && i.to) {
              allocs = true;
              if (!inmem(m.types[t]) || m.types[t].align <= 16) obj[i.to] = newobj(whole(m.types[t].size), m.types[t].align);
            }
            break;
          case Alloc:
            allocs = true;
            // (the offsets in a frame have 32 bits: what is too large for that is memory that rsp moves by)
            if (!once[b] || !f.isnum(i.a) || f.num(i.a) < 0 || f.num(i.a) > 0x3fff0000 - fixed) {
              mf.dynamic = true;
              f.leaf = false;
              break;
            }
            fixed += f.num(i.a);
            obj[i.to] = newobj((uint32_t)f.num(i.a), i.size);
            mf.objs[obj[i.to]].alloc = true;
            break;
        }
      }
      ver[b][v.size()] = n;
    }
    const Type *rt = f.rettype >= 0 ? &m.types[f.rettype] : nullptr;
    bool hidden = rt && inmem(*rt);
    Taken tk;
    std::vector<Param> ps;
    ArgTypes at;
    Ref env = 0;
    for (Param &p : f.params)
      if (p.env) env = p.r;
      else ps.push_back(p), at.push_back({p.cls, p.type, p.narrow, p.pair});
    if (word == 4 && f.variadic && mf.mc->arch != R64) named = 0;
    std::vector<Place> pl = places(at, hidden, &tk);
    named = INT32_MAX;
    for (size_t k = 0; k < ps.size(); k++)
      if (pl[k].ptr) ps[k].type = -1;   // (an address like another)
    mf.nofp = m.opt.nofp;
    mf.guard = m.opt.guard == 2 || (m.opt.guard && allocs);
    if (m.opt.guard) {
      for (const Param &p : f.params) mf.guard = mf.guard || (p.type >= 0 && !inmem(m.types[p.type]));
      for (const CallInfo &c : f.calls) mf.guard = mf.guard || c.rettype >= 0;
    }
    if (mf.guard || mf.nofp) f.leaf = false;   // (an exchange of slots uses the stack: they are relative to rbp)
    // x64: a function all of whose calls are jumps to the function called (tailcall, with a result that is returned or
    // not read) calls nothing itself and needs no frame pointer: a dispatcher is the moves of the arguments and the jump
    if (!f.leaf && m.opt.arch == X64 && !m.opt.ia32 && !m.opt.win && !f.variadic && !f.ehtab && !allocs && !mf.guard && !mf.nofp &&
        !mf.dynamic && !mf.twice) {
      bool all = true, any = false;
      for (int32_t bi : f.order) {
        const Blk &b = f.blk[bi];
        size_t n = b.ins.size();
        while (n && b.ins[n - 1].op == Nop) n--;
        for (size_t k = 0; k < n && all; k++) {
          const Ins &i = b.ins[k];
          if (i.op == Tlv || i.op == Vastart || i.op == Alloc) all = false;
          if (i.op != Call) continue;
          any = true;
          all = k + 1 == n && (b.jarg ? b.jarg == i.to : i.to == 0 || f.tmp[i.to].nuse == 0) && tailcall(b);
        }
        if (!all) break;
      }
      if (all && any) f.leaf = true;
    }
    if (f.variadic && !f.leaf) {
      if (rg->vasize) {
        mf.vafp = tk.ns;
        mf.vaint = tk.ni;
        mf.vaobj = newobj(rg->vasize, 16);
        if (rg->vabelow) mf.objs[mf.vaobj].incoming = true, mf.objs[mf.vaobj].off = -(int32_t)rg->vasize;
      }
      over = newobj(word, word);
      mf.objs[over].incoming = true;
      mf.objs[over].off = (int32_t)((tk.stack + word - 1) & ~(word - 1));
      if (rg->shadow) mf.vaint = tk.ni, mf.objs[over].off = 8 * tk.ni;
    }
    if (hidden) {
      sret = newv(L);
      if (tk.hidden) {
        int32_t o = mf.home[sret] = newobj(word, word);
        mf.objs[o].incoming = true;
        mf.objs[o].off = 0;
        mf.pop = !m.opt.regparm;
      } else
        mf.params.emplace_back(sret, rg->sret);
    }
    std::vector<MIns> entry;
    for (size_t k = 0; k < ps.size(); k++) {
      if (ps[k].type < 0) continue;
      const Type &t = m.types[ps[k].type];
      allocs = true;
      // (an object of whole eightbytes: they are stored whole)
      int32_t o = obj[ps[k].r] = newobj(whole(t.size), t.align > 16 ? 16 : t.align);
      if (pl[k].rest) {
        Mem to, from;
        to.on = from.on = true;
        to.slot = o;
        to.disp = pl[k].rest;
        from.slot = newobj(word, word);
        mf.objs[from.slot].incoming = true;
        mf.objs[from.slot].off = pl[k].off;
        aligned = word;
        move(to, from, t.size - pl[k].rest, entry);
      }
      if (pl[k].off >= 0 && !pl[k].n) {
        mf.objs[o].incoming = true;
        mf.objs[o].off = pl[k].off;
        continue;
      }
      for (int q = 0; q < pl[k].n; q++) {
        const Part &pt = pl[k].p[q];
        uint8_t c = !isfp(pt.cls) ? L : pt.size == 4 && !mf.mc->amode ? S : D;
        int32_t v = newv(c);
        if (pt.r != NoReg) mf.params.emplace_back(v, pt.r);
        MIns st = make(MStore, c);
        st.size = pt.cls == W ? (uint8_t)pt.size : st.sz;
        st.a = v;
        st.mem.on = true;
        st.mem.slot = o;
        st.mem.disp = pt.off;
        entry.push_back(st);
        if (pt.r == NoReg && !pl[k].rest) {
          MIns ld = make(MLoad, L, v);
          ld.size = 8;
          ld.mem.on = true;
          ld.mem.slot = newobj(8, 8);
          mf.objs[ld.mem.slot].incoming = true;
          mf.objs[ld.mem.slot].off = pl[k].off;
          entry.push_back(ld);
        }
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
      q.wide = b.wide != 0;
      q.zero = b.zero;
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
      returned = b.jt == Jret && b.jarg > 0 ? b.jarg : 0;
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
          if (hidden) {
            if (rg->sretback) ci.uses.emplace_back(sret, rg->ret);
          } else {
            Mem a = address(b.jarg, 0);
            std::vector<MIns> am;
            am.swap(pend);
            Place rp = result(*rt);
            aligned = rt->align;
            for (int q = 0; q < rp.n; q++) ci.uses.emplace_back(part(a, rp.p[q], made), rp.p[q].r);
            for (MIns &x : am) made.push_back(x);
          }
        } else if (b.jarg && f.ret != None) {
          ci.uses.emplace_back(use(b.jarg, f.ret), isfp(f.ret) ? rg->fret : rg->ret);
          for (size_t q = b.ins.size(); word == 4 && q-- > 0;)
            if (b.ins[q].op == Rethi) {
              ci.uses.emplace_back(use(b.ins[q].a, W), rg->high);
              break;
            }
        }
        mf.calls[idx] = std::move(ci);
        push(o);
        flush();
        for (MIns &x : made) push(x);
        if (hidden && b.jarg) {
          Ins c;
          c.a = b.jarg;
          c.aux = (int32_t)rt->size;
          c.size = (uint8_t)std::min(rt->align, 16u);
          blit(c, sret);
        }
      } else if (b.jt == Jnz) {
        uint8_t cc = condition(b.jarg, end);
        cur->cc = cc;
      } else if (b.jt == Jtab) {
        cur->jreg = newv(L);
        extend(cur->jreg, b.jarg, L, 4, false);   // (csky: a copy, which is in a register here)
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
          if (i.op == Ehptr && need[i.to]) o.d = i.to, o.fd = rg->eh[0];
          if (i.op == Ehsel && need[i.to]) o.d2 = i.to, o.fd2 = rg->eh[1];
        }
        if (!o.d) o.d = o.d2, o.fd = o.fd2, o.d2 = 0, o.fd2 = NoReg;
        if (o.d) push(o);
      }
      if (k == 0) {
        loc = 0;
        for (MIns &x : entry) push(x);
        if (env && need[env]) mf.params.emplace_back(env, rg->env);
        for (size_t q = 0; q < ps.size(); q++) {
          if (ps[q].type >= 0) {
            if (need[ps[q].r]) {
              MIns o = make(MLea, L, ps[q].r);
              o.mem.on = true;
              o.mem.slot = obj[ps[q].r];
              push(o);
            }
          } else if (pl[q].off < 0) {
            if (!need[ps[q].r]) continue;
            int8_t r = pl[q].p[0].r;
            if (isfp(ps[q].cls) && !isfreg(r)) {   // (a float in a general register)
              MIns mv = make(MFmov, ps[q].cls, ps[q].r);
              mv.a = newv(L);
              push(mv);
              mf.params.emplace_back(mv.a, r);
            } else
              mf.params.emplace_back(ps[q].r, r);
          } else if (need[ps[q].r]) {
            int32_t o = newobj(word, word);
            mf.objs[o].incoming = true;
            mf.objs[o].off = pl[q].off;
            if (pl[q].size < 8) {   // (packed: it is no slot of a register's size)
              MIns ld = make(MLoad, ps[q].cls, ps[q].r);
              ld.size = pl[q].size;
              ld.sign = ps[q].narrow < 0;
              ld.mem.on = true;
              ld.mem.slot = o;
              push(ld);
            } else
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
                if (isfp(p.cls) && x.con.sym < 0 && bits && !fpimm(bits, p.cls)) x.fcon = pool.get(bits, p.cls == S ? 4 : 8);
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
};

std::unique_ptr<Sel> x64_sel(Module &m, Fn &f, Pool &pool);
std::unique_ptr<Sel> a64_sel(Module &m, Fn &f, Pool &pool);
std::unique_ptr<Sel> r64_sel(Module &m, Fn &f, Pool &pool);
std::unique_ptr<Sel> csky_sel(Module &m, Fn &f, Pool &pool);
std::unique_ptr<Sel> mips_sel(Module &m, Fn &f, Pool &pool);

}  // namespace cg
