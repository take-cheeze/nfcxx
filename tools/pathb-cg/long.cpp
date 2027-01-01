// 32-bit x86 and csky have no register for a value of class l: each becomes two of class w, its low and its high half, and each instruction on one a few
// on words (as QBE's i386/long.c). This runs on the SSA form before the optimizer, which cleans up behind it: what is known of the halves
// (an extended word, a constant) folds there.
#include "ir.h"

namespace cg {

namespace {

struct Split {
  Module &m;
  Fn &f;
  std::vector<Ref> lo, hi;   // of the temporaries of class l
  std::vector<Ins> out;
  int32_t loc = 0;
  Split(Module &mod, Fn &fn) : m(mod), f(fn) {}

  bool islong(Ref r) const { return r > 0 && (size_t)r < lo.size() && lo[r]; }
  bool single(uint8_t c) const { return (m.opt.mips && c == S) || (m.opt.flen && c == S) || (m.opt.flen == 64 && c == D); }   // (floats that stay in the FPU's registers)
  Ref half(Ref r, bool high) {
    if (r > 0) {
      if (!islong(r)) throw Error{"a word used as a long"};
      return high ? hi[r] : lo[r];
    }
    if (r == 0) throw Error{"a missing operand"};
    if (!f.isnum(r)) return high ? f.number(0) : r;   // (an address)
    return f.number((int32_t)(high ? f.num(r) >> 32 : f.num(r)));
  }
  Ref low(Ref r) { return islong(r) ? lo[r] : r < 0 && f.isnum(r) ? f.number((int32_t)f.num(r)) : r; }
  Ins &put(uint8_t op, Ref a, Ref b, Ref to) {
    Ins i;
    i.op = op;
    i.cls = i.acls = W;
    i.a = a;
    i.b = b;
    i.to = to;
    i.loc = loc;
    out.push_back(i);
    return out.back();
  }
  Ref op(uint8_t o, Ref a, Ref b = 0) {
    Ref to = f.newtmp(W);
    put(o, a, b, to);
    return to;
  }
  Ref cmp(uint8_t cc, Ref a, Ref b, Ref to = 0) {
    if (!to) to = f.newtmp(W);
    put(Cmp, a, b, to).cc = cc;
    return to;
  }
  Ref num(int32_t v) { return f.number(v); }
  void set(Ref to, Ref l, Ref h) {
    put(Copy, l, 0, lo[to]);
    put(Copy, h, 0, hi[to]);
  }
  Ref next(Ref p) { return op(Add, p, num(4)); }
  Ref mulh(Ref a, Ref b, bool sign) {
    Ref r = op(Mulh, a, b);
    out.back().sign = sign;
    return r;
  }

  void shift(const Ins &i) {
    Ref a = half(i.a, false), b = half(i.a, true), n = low(i.b), l, h;
    if (f.isnum(n)) {
      int v = (int)(f.num(n) & 63);
      if (v == 0) return set(i.to, a, b);
      if (v >= 32) {
        Ref k = num(v - 32);
        if (i.op == Shl) l = num(0), h = op(Shl, a, k);
        else l = op(i.op, b, k), h = i.op == Shr ? num(0) : op(Sar, b, num(31));
        return set(i.to, l, h);
      }
      Ref k = num(v), r = num(32 - v);
      if (i.op == Shl) l = op(Shl, a, k), h = op(Or, op(Shl, b, k), op(Shr, a, r));
      else l = op(Or, op(Shr, a, k), op(Shl, b, r)), h = op(i.op, b, k);
      return set(i.to, l, h);
    }
    // far: all ones when the count is 32 or more. What goes from one half to the other is shifted by 1 and then by 31 - s, so that a count of
    // 0 moves nothing.
    Ref s = op(And, n, num(31)), far = op(Neg, op(And, op(Shr, n, num(5)), num(1))), near = op(Xor, far, num(-1)), r = op(Xor, s, num(31));
    if (i.op == Shl) {
      Ref x = op(Shl, a, s), y = op(Or, op(Shl, b, s), op(Shr, op(Shr, a, num(1)), r));
      l = op(And, x, near);
      h = op(Or, op(And, y, near), op(And, x, far));
    } else {
      Ref x = op(i.op, b, s), y = op(Or, op(Shr, a, s), op(Shl, op(Shl, b, num(1)), r));
      l = op(Or, op(And, y, near), op(And, x, far));
      h = op(And, x, near);
      if (i.op == Sar) h = op(Or, h, op(And, op(Sar, b, num(31)), far));
    }
    set(i.to, l, h);
  }
  void compare(const Ins &i) {
    Ref a = half(i.a, false), b = half(i.a, true), c = half(i.b, false), d = half(i.b, true);
    if (i.cc == CcE || i.cc == CcNE) {
      cmp(i.cc, op(Or, op(Xor, a, c), op(Xor, b, d)), num(0), i.to);
      return;
    }
    if (f.isnum(c) && f.num(c) == 0 && f.isnum(d) && f.num(d) == 0 && (i.cc == CcL || i.cc == CcGE)) {   // the sign
      cmp(i.cc, b, d, i.to);
      return;
    }
    uint8_t strict, below;   // of the high halves, and of the low ones when they are equal
    switch (i.cc) {
      case CcL: strict = CcL, below = CcB; break;
      case CcLE: strict = CcL, below = CcBE; break;
      case CcG: strict = CcG, below = CcA; break;
      case CcGE: strict = CcG, below = CcAE; break;
      case CcB: strict = CcB, below = CcB; break;
      case CcBE: strict = CcB, below = CcBE; break;
      case CcA: strict = CcA, below = CcA; break;
      default: strict = CcA, below = CcAE; break;
    }
    Ref x = cmp(strict, b, d), y = cmp(CcE, b, d), z = cmp(below, a, c);
    put(Or, x, op(And, y, z), i.to);
  }
  void divide(const Ins &i) {
    int64_t v = f.isnum(i.b) ? f.num(i.b) : 0;
    if ((i.op == Udiv || i.op == Urem) && v > 0 && !(v & (v - 1))) {
      Ins j = i;
      if (i.op == Udiv) j.op = Shr, j.b = f.number(__builtin_ctzll((uint64_t)v)), shift(j);
      else set(i.to, op(And, half(i.a, false), num((int32_t)(v - 1))), op(And, half(i.a, true), num((int32_t)((v - 1) >> 32))));
      return;
    }
    libgcc(i, i.op == Div ? "__divdi3" : i.op == Rem ? "__moddi3" : i.op == Udiv ? "__udivdi3" : "__umoddi3");
  }
  void libgcc(const Ins &i, const char *name) {   // (as gcc calls it)
    Con c;
    c.sym = m.sym(name);
    CallInfo ci;
    ci.eh = EhNever;
    for (Ref r : {i.a, i.b}) args(ci.args, {L, -1, r, 0});
    f.leaf = false;
    f.calls.push_back(std::move(ci));
    result(put(Call, f.addcon(c), 0, lo[i.to]), (int32_t)f.calls.size() - 1, i.to);
  }
  void args(std::vector<Arg> &v, Arg a) {
    if (a.type >= 0 || a.cls != L) {
      if (a.type >= 0 || a.cls != D) a.r = low(a.r);   // (a double's constant is its 8 bytes)
      return v.push_back(a);
    }
    v.push_back({W, -1, half(a.r, false), 0, true});
    v.push_back({W, -1, half(a.r, true), 0});
  }
  void result(Ins &call, int32_t info, Ref to) {
    call.aux = info;
    Ref r = call.to;
    put(Callhi, r, 0, hi[to]);
  }

  void one(Ins i) {
    loc = i.loc;
    if (i.op == Call) {
      CallInfo &c = f.calls[i.aux];
      std::vector<Arg> v;
      int32_t named = 0;   // (of a variadic call: the words that the named arguments are)
      for (size_t k = 0; k < c.args.size(); k++) {
        args(v, c.args[k]);
        if ((int32_t)k + 1 == c.named) named = (int32_t)v.size();
      }
      c.named = named;
      c.args = std::move(v);
      i.a = low(i.a);
      bool two = i.cls == L && c.rettype < 0;
      Ref to = i.to;
      if (!single(i.cls)) i.cls = i.acls = W;
      if (two && to) i.to = lo[to];
      out.push_back(i);
      if (two && to) put(Callhi, i.to, 0, hi[to]);
      return;
    }
    if (i.op == Cmp && islong(i.to)) {   // (a long's 0 or 1)
      Ref l = f.newtmp(W), to = i.to;
      i.to = l;
      i.cls = W;
      one(i);
      return set(to, l, num(0));
    }
    if (i.op == Cmp && i.acls == L) return compare(i);
    if (i.op == Store && i.size == 8 && !single(i.cls)) {   // (a double of ilp32d is stored whole)
      Ref p = low(i.b);
      put(Store, half(i.a, false), p, 0).size = 4;
      Ref q = next(p);
      put(Store, half(i.a, true), q, 0).size = 4;
      return;
    }
    if (!islong(i.to)) {
      if (i.cls != D && i.acls != D) i.a = low(i.a), i.b = low(i.b);
      else i.a = islong(i.a) ? lo[i.a] : i.a, i.b = islong(i.b) ? lo[i.b] : i.b;
      if (i.cls == L) i.cls = W;
      if (i.acls == L) i.acls = W;
      out.push_back(i);
      return;
    }
    switch (i.op) {
      case Copy: return set(i.to, half(i.a, false), half(i.a, true));
      case Add: case Sub: {
        Ref a = half(i.a, false), b = half(i.b, false), l = op(i.op, a, b), c = i.op == Add ? cmp(CcB, l, b) : cmp(CcB, a, b);
        return set(i.to, l, op(i.op, op(i.op, half(i.a, true), half(i.b, true)), c));
      }
      case Neg: {
        Ref a = half(i.a, false), c = cmp(CcNE, a, num(0));
        return set(i.to, op(Neg, a), op(Sub, op(Neg, half(i.a, true)), c));
      }
      case And: case Or: case Xor: {
        Ref l = op(i.op, half(i.a, false), half(i.b, false));
        return set(i.to, l, op(i.op, half(i.a, true), half(i.b, true)));
      }
      case Mul: {
        if (m.opt.csky || m.opt.nomul) {   // (no instruction has the high half of a product)
          if (f.isnum(i.b) || f.isnum(i.a))
            if (int64_t v = f.num(f.isnum(i.b) ? i.b : i.a); v > 0 && !(v & (v - 1))) {
              Ins j = i;
              j.op = Shl, j.a = f.isnum(i.b) ? i.a : i.b, j.b = f.number(__builtin_ctzll((uint64_t)v));
              return shift(j);
            }
          return libgcc(i, "__muldi3");
        }
        Ref a = half(i.a, false), b = half(i.a, true), c = half(i.b, false), d = half(i.b, true);
        if (wide(i.a) && wide(i.b)) {   // (of two extended words)
          Ref h = mulh(a, c, true);
          return set(i.to, op(Mul, a, c), h);
        }
        // (the cross products first: fewer words are live across the wide one)
        Ref x = op(Add, op(Mul, a, d), op(Mul, b, c)), h = mulh(a, c, false);
        return set(i.to, op(Mul, a, c), op(Add, h, x));
      }
      case Div: case Rem: case Udiv: case Urem: return divide(i);
      case Shl: case Shr: case Sar: return shift(i);
      case Ext: {
        Ref a = low(i.a);
        if (i.size < 4) {
          a = op(Ext, a);
          out.back().size = i.size;
          out.back().sign = i.sign;
        }
        return set(i.to, a, i.sign ? op(Sar, a, num(31)) : num(0));
      }
      case Load: case Vload: {
        Ref p = low(i.a), l = op(i.op, p);
        out.back().size = i.size == 8 ? 4 : i.size;
        out.back().sign = i.sign;
        if (i.size < 8) return set(i.to, l, i.sign ? op(Sar, l, num(31)) : num(0));
        Ref q = next(p), h = op(i.op, q);
        out.back().size = 4;
        return set(i.to, l, h);
      }
    }
    throw Error{"an operation on longs (" + std::to_string(i.op) + ")"};
  }
  bool wide(Ref r) {   // a word with its sign extended
    if (r < 0) return f.isnum(r) && f.num(r) == (int32_t)f.num(r);
    const Tmp &t = f.tmp[r];
    return signs[r] && t.cls == L;
  }
  std::vector<char> signs;

  void run() {
    size_t n = f.tmp.size();
    lo.assign(n, 0), hi.assign(n, 0), signs.assign(n, 0);
    for (size_t r = 1; r < n; r++)
      if (isfp(f.tmp[r].cls) && f.tmp[r].cls != None && !single(f.tmp[r].cls)) throw Error{"floating point is not supported on i386"};
    for (const Blk &b : f.blk)
      for (const Ins &i : b.ins) {
        if (isfp(i.cls) && i.cls != None && i.op != Nop && !single(i.cls)) throw Error{"floating point is not supported on i386"};
        if ((i.op == Xadd || i.op == Cmpxchg0 || i.op == Cmpxchg1) && i.cls == L) throw Error{"an atomic operation on a long is not supported on i386"};
        if (i.op == Ext && i.cls == L && i.sign) signs[i.to] = 1;
      }
    for (const CallInfo &c : f.calls)
      for (const Arg &a : c.args)
        if (a.type < 0 && isfp(a.cls) && !single(a.cls)) throw Error{"floating point is not supported on i386"};
    if (isfp(f.ret) && f.ret != None && !single(f.ret)) throw Error{"floating point is not supported on i386"};
    if (f.ehtab && !m.opt.emutls() && !m.opt.rv32) throw Error{"landing pads are not supported on i386"};
    for (size_t r = 1; r < n; r++)
      if (f.tmp[r].cls == L) {
        Ref a = f.newtmp(W), b = f.newtmp(W);
        lo[r] = a, hi[r] = b;
        f.tmp[r].cls = W;   // (no longer used)
      }
    std::vector<Param> ps;
    for (const Param &p : f.params)
      if (islong(p.r)) {
        ps.push_back({W, -1, lo[p.r], false, 0, true});
        ps.push_back({W, -1, hi[p.r], false, 0});
      } else
        ps.push_back(p);
    f.params = std::move(ps);
    // (wide() asks for the class that a temporary had)
    for (size_t r = 1; r < n; r++)
      if (lo[r]) f.tmp[r].cls = L;
    for (int32_t bi : f.order) {
      Blk &b = f.blk[bi];
      std::vector<Phi> phi;
      for (Phi &p : b.phi) {
        if (!islong(p.to)) {
          if (p.cls != D)
            for (Ref &r : p.arg) r = low(r);
          phi.push_back(std::move(p));
          continue;
        }
        Phi l{lo[p.to], W, p.blk, {}}, h{hi[p.to], W, p.blk, {}};
        for (Ref r : p.arg) l.arg.push_back(half(r, false)), h.arg.push_back(half(r, true));
        phi.push_back(std::move(l));
        phi.push_back(std::move(h));
      }
      b.phi = std::move(phi);
      out.clear();
      for (const Ins &i : b.ins) one(i);
      loc = b.loc;
      if (b.jt == Jret && b.jarg && f.ret == L && f.rettype < 0) {
        put(Rethi, half(b.jarg, true), 0, 0);
        b.jarg = half(b.jarg, false);
      } else
        b.jarg = b.jarg ? f.ret == D && b.jt == Jret && f.rettype < 0 ? b.jarg : low(b.jarg) : 0;
      b.ins = out;
    }
    if (f.ret == L) f.ret = W;
    for (size_t r = 1; r < n; r++)
      if (lo[r]) f.tmp[r].cls = W;
    for (int32_t bi : f.order) {
      const Blk &b = f.blk[bi];
      for (const Phi &p : b.phi) f.tmp[p.to].blk = bi, f.tmp[p.to].ins = -1;
      for (size_t k = 0; k < b.ins.size(); k++)
        if (Ref r = b.ins[k].to) f.tmp[r].blk = bi, f.tmp[r].ins = (int32_t)k;
    }
    for (const Param &p : f.params) f.tmp[p.r].blk = 0, f.tmp[p.r].ins = -1;
  }
};

}  // namespace

void split_longs(Module &m, Fn &f) { Split(m, f).run(); }

}  // namespace cg
