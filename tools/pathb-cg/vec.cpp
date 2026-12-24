// The loop vectorizer: a counted loop whose body works on elements of arrays gets a loop of 16-byte vectors (-Y: 32) in front of it. The scalar
// loop stays and does what is left.
//
//   N:  jnz (i0 cc n), C, H
//   C:  the number of iterations, from i0 and n; vt = that, down to a multiple of the lanes; the tests for overlap; jnz .., Q, H
//   Q:  the values that do not change, in all lanes
//   V:  x = phi(x0, x2) ...; the body, on vectors; x2 = x + step * lanes; jnz (k2 != vt), V, R
//   R:  the sums of the lanes; jmp H, with the inductions behind the vt iterations
//   H:  the scalar loop
//
// The number of iterations is known before the loop, so no comparison in it can overflow. The scalar arithmetic of the addresses is
// copied as it is, and only its step has to be known: an access is a vector's when its address goes on by the size of an element. Two
// accesses of which one writes are of the same address (then they keep their order), a known distance of at least a vector apart, or
// compared in C.
//
// 32-byte vectors (class Y) are in Q, V and R only (Blk::wide), whose instructions all are VEX ones. The end of R clears the high halves of
// the registers (Blk::zero), so the rest of the function can stay as it is: there is no call and no return with one that is not clear.
#include <algorithm>

#include "ir.h"

namespace cg {
namespace {

struct Vectorizer {
  Fn &f;
  const Options &opt;
  explicit Vectorizer(Fn &fn, const Options &o) : f(fn), opt(o) {}

  enum Kind : uint8_t { Out, Lin, Lane, Mask, Red };   // outside of the loop; steps by coef; an element; a comparison's; a reduction
  struct Info {
    Kind k = Out;
    bool flip = false;     // Mask: the lanes are the opposite
    int64_t coef = 0;      // Lin
    int red = 0;
  };
  std::vector<Info> info;
  std::vector<char> in;    // the temporaries of the loop
  struct Ind {
    Ref phi, init;
    int64_t step;
    uint8_t cls;
    Ref x0 = 0, x = 0, x2 = 0, end = 0;
  };
  struct Redn {
    Ref phi, init, cur;
    uint8_t op = Nop, cls;
    Ref v0 = 0, v = 0, end = 0;
  };
  struct Acc {
    Ref at, root;
    int64_t off;
    bool store;
  };
  std::vector<Ind> ind;
  std::vector<Redn> red;
  std::vector<Acc> acc;
  std::vector<int32_t> body;
  int esz = 0;             // the bytes of an element
  bool sgn = false;
  int vs = 16;             // the bytes of a vector, and its class
  uint8_t vc = X;
  Ref first = 0;           // the induction that the loop's test is of

  Ins *def(Ref r) {
    if (r <= 0) return nullptr;
    Tmp &t = f.tmp[r];
    return t.ins >= 0 && t.blk >= 0 ? &f.blk[t.blk].ins[t.ins] : nullptr;
  }
  static int width(uint8_t c) { return c == W || c == S ? 4 : 8; }
  bool lanes(uint8_t c) {
    if (!esz) esz = width(c);
    return esz == width(c);
  }
  bool scalar(Ref r) { return r <= 0 || info[r].k == Lin || (info[r].k == Out && !in[r]); }
  int64_t coef(Ref r) { return r > 0 ? info[r].coef : 0; }
  // Is R what a lane operation of class C can take?
  bool operand(Ref r, uint8_t c) {
    if (r < 0) return f.isnum(r);
    if (r == 0) return false;
    const Info &i = info[r];
    if (i.k == Lane || i.k == Mask) return f.tmp[r].cls == c;
    if (i.k == Lin) return !isfp(c) && !isfp(f.tmp[r].cls) && (f.tmp[r].cls == c || c == W);
    return i.k == Out && !in[r] && isfp(f.tmp[r].cls) == isfp(c) && (f.tmp[r].cls == c || c == W);
  }
  bool access(Ref at, uint8_t cls, uint8_t size, bool store) {
    if (size != width(cls) || !lanes(cls) || at <= 0 || f.tmp[at].cls != L || info[at].k != Lin || info[at].coef != size || acc.size() >= 16) return false;
    Acc a{at, at, 0, store};
    for (Ins *d = def(a.root); d && d->op == Add && d->cls == L && d->a > 0 && f.isnum(d->b); d = def(a.root)) a.off += f.num(d->b), a.root = d->a;
    acc.push_back(a);
    return true;
  }

  bool classify(const Ins &i) {
    if (i.op == Nop) return true;
    if (i.op == Load) {
      if (!access(i.a, i.cls, i.size, false)) return false;
      info[i.to].k = Lane;
      return true;
    }
    if (i.op == Store) return !(i.cls == X) && operand(i.a, i.cls) && access(i.b, i.cls, i.size, true);
    if (i.to <= 0) return false;
    // reductions
    for (Ref r : {i.a, i.b}) {
      if (r <= 0 || info[r].k != Red) continue;
      Redn &d = red[info[r].red];
      Ref o = r == i.a ? i.b : i.a;
      uint8_t op = i.op == Sub ? (uint8_t)Add : i.op;
      if (r != d.cur || o == r || i.cls != d.cls || !lanes(i.cls) || !operand(o, i.cls)) return false;
      if (i.op == Sub && (r != i.a || isfp(i.cls))) return false;
      if (op != Add && op != And && op != Or && op != Xor) return false;
      if (isfp(i.cls) && (op != Add || !opt.assoc)) return false;
      if (d.op != Nop && d.op != op) return false;
      d.op = op;
      d.cur = i.to;
      info[i.to].k = Red;
      info[i.to].red = info[r].red;
      return true;
    }
    if (i.op != Select && scalar(i.a) && scalar(i.b)) {
      Info &t = info[i.to];
      int64_t a = coef(i.a), b = coef(i.b), v;
      bool nb = f.isnum(i.b), ok = false;
      switch (i.op) {
        case Add: ok = !isfp(i.cls) && !__builtin_add_overflow(a, b, &v); break;
        case Sub: ok = !isfp(i.cls) && !__builtin_sub_overflow(a, b, &v); break;
        case Mul: ok = !isfp(i.cls) && nb && !__builtin_mul_overflow(a, f.num(i.b), &v); break;
        case Shl: ok = nb && (uint64_t)f.num(i.b) < 32 && !__builtin_mul_overflow(a, (int64_t)1 << f.num(i.b), &v); break;
        case Ext:
          v = a;
          if (i.size != 4 || i.a <= 0) break;
          if (i.cls == W || info[i.a].k == Out) ok = true;
          else if (i.a == first && i.cls == L) {
            const Ind *p = nullptr;
            for (const Ind &q : ind)
              if (q.phi == first) p = &q;
            // (no value of the induction is negative when the first is not)
            ok = i.sign == sgn || (sgn && f.isnum(p->init) && (int32_t)f.num(p->init) >= 0);
          }
          break;
      }
      // (an l value that a w operation takes part in: its low half steps by the same, but no address can come from it)
      if (ok && i.cls == L && i.op != Ext)
        for (Ref r : {i.a, i.b})
          if (r > 0 && f.tmp[r].cls != L) ok = false;
      if (!ok) return false;
      t.k = Lin;
      t.coef = v;
      return true;
    }
    Info &t = info[i.to];
    switch (i.op) {
      case Mul:
        if (i.cls == L) return false;
        // fall through
      case Add: case Sub: t.k = Lane; return lanes(i.cls) && operand(i.a, i.cls) && operand(i.b, i.cls);
      case Div: t.k = Lane; return isfp(i.cls) && lanes(i.cls) && operand(i.a, i.cls) && operand(i.b, i.cls);
      case And: case Or: case Xor: t.k = Lane; return !isfp(i.cls) && lanes(i.cls) && operand(i.a, i.cls) && operand(i.b, i.cls);
      case Neg: t.k = Lane; return lanes(i.cls) && operand(i.a, i.cls);
      case Sar:
        if (i.cls == L) return false;
        // fall through
      case Shl: case Shr: t.k = Lane; return lanes(i.cls) && operand(i.a, i.cls) && f.isnum(i.b);
      case Cast: t.k = Lane; return lanes(i.cls) && width(i.acls) == width(i.cls) && operand(i.a, i.acls);
      case Cmp:
        t.k = Mask;
        t.flip = i.cc == CcNE || i.cc == CcGE || i.cc == CcLE || i.cc == CcAE || i.cc == CcBE;
        return i.acls == W && lanes(W) && operand(i.a, W) && operand(i.b, W);
      case Select: {
        Ref c = i.aux;
        t.k = Lane;
        return !isfp(i.cls) && c > 0 && (info[c].k == Mask || info[c].k == Lane) && f.tmp[c].cls == W && width(i.cls) == 4 && lanes(i.cls) && operand(i.a, i.cls) && operand(i.b, i.cls);
      }
    }
    return false;
  }

  // ---- what is built

  int32_t at = 0;          // the block that gets the instructions
  Ref put(Ins i, uint8_t cls) {
    i.cls = cls;
    i.to = f.newtmp(cls);
    i.loc = loc;
    f.blk[at].ins.push_back(i);
    return i.to;
  }
  int32_t loc = 0;
  Ref op(uint8_t o, uint8_t cls, Ref a, Ref b = 0) {
    Ins i;
    i.op = o;
    i.acls = cls;
    i.a = a;
    i.b = b;
    return put(i, cls);
  }
  Ref test(uint8_t cc, uint8_t acls, Ref a, Ref b) {
    Ins i;
    i.op = Cmp;
    i.cc = cc;
    i.acls = acls;
    i.a = a;
    i.b = b;
    return put(i, W);
  }
  Ref ext(Ref a, uint8_t cls, bool sign) {
    Ins i;
    i.op = Ext;
    i.size = 4;
    i.sign = sign;
    i.a = a;
    return put(i, cls);
  }
  Ref vec(uint8_t o, uint8_t e, Ref a, Ref b = 0, int32_t aux = 0) {
    Ins i;
    i.op = Vec;
    i.cc = o;
    i.acls = e;
    i.a = a;
    i.b = b;
    i.aux = aux;
    return put(i, o == VLow ? e : vc);
  }
  Ref vconst(uint64_t lo, uint64_t hi) { return vec(VConst, L, f.number((int64_t)lo), f.number((int64_t)hi)); }
  static uint64_t twice(int64_t v) { return (uint64_t)(uint32_t)v | (uint64_t)v << 32; }
  int32_t newblk() {
    f.blk.emplace_back();
    f.blk.back().loc = loc;
    return (int32_t)f.blk.size() - 1;
  }

  typedef std::vector<Ref> Map;
  // The scalar R in the block AT, where M has the inductions.
  Ref clone(Ref r, Map &m) {
    if (r <= 0 || !in[r]) return r;
    if (m[r]) return m[r];
    Ins i = *def(r);
    if (i.op == Ext && i.cls == L && i.a > 0 && in[i.a]) return m[r] = clone(i.a, m);   // (the first induction, which is an l here)
    i.a = clone(i.a, m);
    if (i.b) i.b = clone(i.b, m);
    return m[r] = put(i, i.cls);
  }

  int32_t Q = 0, V = 0;
  Map mv;                                          // the scalars of V
  std::vector<Ref> lane;                           // the vectors
  std::vector<std::pair<std::pair<Ref, int>, Ref>> all;   // the vectors of what does not change
  Ref steady(Ref r, uint8_t e) {                   // R in all lanes, made in Q
    for (auto &p : all)
      if (p.first.first == r && p.first.second == e) return p.second;
    int32_t was = at;
    at = Q;
    Ref v;
    if (f.isnum(r)) {
      uint64_t k = width(e) == 4 ? twice(f.num(r)) : (uint64_t)f.num(r);
      v = vconst(k, k);
    } else
      v = vec(VBcast, e, r);
    at = was;
    all.push_back({{r, e}, v});
    return v;
  }
  Ref fixed(uint64_t lo, uint64_t hi) {
    int32_t was = at;
    at = Q;
    Ref v = vconst(lo, hi);
    at = was;
    return v;
  }
  Ref ramp(uint8_t e, uint64_t c) {                // 0, c, 2 * c ...
    int32_t was = at;
    uint8_t w = vc;
    at = Q, vc = X;
    auto from = [&](uint64_t k) { return e == L ? vconst(k * c, (k + 1) * c) : vconst((uint32_t)(k * c) | (k + 1) * c << 32, (uint32_t)((k + 2) * c) | (k + 3) * c << 32); };
    Ref r = from(0), h = w == Y ? from(e == L ? 2 : 4) : 0;
    vc = w;
    if (h) r = vec(VPair, L, r, h);
    at = was;
    return r;
  }
  Ref value(Ref r, uint8_t e) {
    if (r > 0 && info[r].k == Mask) {
      if (!info[r].flip) return vec(VShr, W, lane[r], 0, 31);
      return vec(VAdd, W, lane[r], steady(f.number(1), W));
    }
    if (r > 0 && info[r].k == Lane) return lane[r];
    if (r > 0 && info[r].k == Lin) {
      Ref v = vec(VBcast, e, clone(r, mv));
      int64_t c = info[r].coef;
      if (!c) return v;
      return vec(VAdd, e, v, ramp(e, (uint64_t)c));
    }
    return steady(r, e);
  }
  Ref mask(Ref c, bool *flip) {
    if (info[c].k == Mask) return *flip = info[c].flip, lane[c];
    *flip = true;
    return vec(VEq, W, lane[c], steady(f.number(0), W));
  }
  void build(const Ins &i) {
    if (i.op == Nop) return;
    if (i.op == Load) {
      Ins l;
      l.op = Load;
      l.size = (uint8_t)vs;
      l.a = clone(i.a, mv);
      lane[i.to] = put(l, vc);
      return;
    }
    if (i.op == Store) {
      Ins s;
      s.op = Store;
      s.cls = vc;
      s.size = (uint8_t)vs;
      s.a = value(i.a, i.cls);
      s.b = clone(i.b, mv);
      s.loc = loc;
      f.blk[at].ins.push_back(s);
      return;
    }
    const Info &t = info[i.to];
    if (t.k == Lin) return;   // (made where it is used)
    if (t.k == Red) {
      Redn &d = red[t.red];
      Ref o = i.a > 0 && info[i.a].k == Red ? i.b : i.a;
      Ref v = value(o, i.cls);
      d.v = vec(i.op == Sub ? VSub : i.op == Add ? VAdd : i.op == And ? VAnd : i.op == Or ? VOr : VXor, i.cls, d.v, v);
      return;
    }
    uint8_t e = i.cls;
    Ref r = 0;
    switch (i.op) {
      case Add: case Sub: case Div: case And: case Or: case Xor: {
        Ref a = value(i.a, e), b = value(i.b, e);
        r = vec(i.op == Add ? VAdd : i.op == Sub ? VSub : i.op == Div ? VDiv : i.op == And ? VAnd : i.op == Or ? VOr : VXor, e, a, b);
        break;
      }
      case Mul: {
        Ref a = value(i.a, e), b = value(i.b, e);
        if (isfp(e)) {
          r = vec(VMul, e, a, b);
          break;
        }
        if (vc == Y) {
          r = vec(VMull, W, a, b);
          break;
        }
        // (SSE2 has the products of the lanes 0 and 2)
        Ref even = vec(VMul, W, a, b), odd = vec(VMul, W, vec(VShr, L, a, 0, 32), vec(VShr, L, b, 0, 32));
        r = vec(VUnpk, W, vec(VShuf, W, even, 0, 8), vec(VShuf, W, odd, 0, 8));
        break;
      }
      case Neg: {
        Ref a = value(i.a, e);
        if (isfp(e)) r = vec(VXor, e, a, e == S ? fixed(0x8000000080000000ull, 0x8000000080000000ull) : fixed(1ull << 63, 1ull << 63));
        else r = vec(VSub, e, steady(f.number(0), e), a);
        break;
      }
      case Shl: case Shr: case Sar: r = vec(i.op == Shl ? VShl : i.op == Shr ? VShr : VSar, e, value(i.a, e), 0, (int32_t)(f.num(i.b) & (e == W ? 31 : 63))); break;
      case Cast: r = value(i.a, i.acls); break;
      case Cmp: {
        Ref a = value(i.a, W), b = value(i.b, W);
        uint8_t cc = i.cc;
        if (cc == CcB || cc == CcAE || cc == CcBE || cc == CcA) {
          Ref top = fixed(0x8000000080000000ull, 0x8000000080000000ull);
          a = vec(VXor, W, a, top);
          b = vec(VXor, W, b, top);
        }
        if (cc == CcE || cc == CcNE) r = vec(VEq, W, a, b);
        else if (cc == CcL || cc == CcGE || cc == CcB || cc == CcAE) r = vec(VGt, W, b, a);
        else r = vec(VGt, W, a, b);
        break;
      }
      case Select: {
        bool flip;
        Ref m = mask(i.aux, &flip), a = value(i.a, e), b = value(i.b, e);
        if (flip) std::swap(a, b);
        r = vec(VOr, W, vec(VAnd, W, a, m), vec(VAndn, W, m, b));
        break;
      }
    }
    lane[i.to] = r;
  }

  bool loop(int32_t H) {
    int32_t P, T, B, E;
    {
      Blk &h = f.blk[H];
      if (h.cold || h.pad >= 0 || h.jt != Jnz || h.pred.size() != 2 || h.phi.empty() || h.phi.size() > 8 || h.s1 == h.s2) return false;
      auto back = [&](int32_t p) { return f.blk[H].dpre <= f.blk[p].dpre && f.blk[p].dpre < f.blk[H].dpost; };
      if (back(h.pred[0]) == back(h.pred[1])) return false;
      T = back(h.pred[0]) ? h.pred[0] : h.pred[1];
      P = T == h.pred[0] ? h.pred[1] : h.pred[0];
      if (T == H) return false;
      B = h.s1;
      E = h.s2;
    }
    // the blocks of the body
    bool one = true;   // the loop goes on when its test holds
    body.clear();
    auto chain = [&](int32_t b) {
      body.clear();
      for (int n = 0; n < 16; n++, b = f.blk[b].s1) {
        const Blk &k = f.blk[b];
        if (k.pred.size() != 1 || k.jt != Jjmp || !k.phi.empty() || k.eh >= 0 || k.pad >= 0) return false;
        body.push_back(b);
        if (k.s1 == H) return b == T;
      }
      return false;
    };
    if (!chain(B)) {
      std::swap(B, E);
      one = false;
      if (!chain(B)) return false;
    }
    const Ins *cmp = nullptr;
    for (const Ins &i : f.blk[H].ins) {
      if (i.op == Nop) continue;
      if (cmp || i.op != Cmp) return false;
      cmp = &i;
    }
    if (!cmp || cmp->to != f.blk[H].jarg || isfp(cmp->acls)) return false;
    loc = f.blk[H].loc;

    info.assign(f.tmp.size(), Info());
    in.assign(f.tmp.size(), 0);
    ind.clear(), red.clear(), acc.clear(), all.clear();
    esz = 0;
    in[cmp->to] = 1;
    for (const Phi &p : f.blk[H].phi) in[p.to] = 1;
    for (int32_t b : body)
      for (const Ins &i : f.blk[b].ins)
        if (i.op != Nop && i.to > 0) in[i.to] = 1;

    std::vector<Ref> latch;
    for (const Phi &p : f.blk[H].phi) {
      size_t q = p.blk[0] == T ? 0 : 1;
      Ref l = p.arg[q], init = p.arg[1 - q];
      const Ins *d = def(l);
      if (d && d->op == Add && d->a == p.to && f.isnum(d->b) && !isfp(p.cls) && d->cls == p.cls) {
        int64_t c = p.cls == W ? (int64_t)(int32_t)f.num(d->b) : f.num(d->b);
        if (c > 1 << 20 || c < -(1 << 20)) return false;
        ind.push_back({p.to, init, c, p.cls});
        info[p.to].k = Lin;
        info[p.to].coef = c;
      } else {
        info[p.to].k = Red;
        info[p.to].red = (int)red.size();
        Redn r;
        r.phi = r.cur = p.to;
        r.init = init;
        r.cls = p.cls;
        red.push_back(r);
        latch.push_back(l);
      }
    }
    // the test: first cc n
    uint8_t cc = one ? cmp->cc : invert(cmp->cc), k = cmp->acls;
    Ref n = cmp->b;
    first = cmp->a;
    if (first <= 0 || info[first].k != Lin) {
      static const uint8_t Swap[16] = {0, 0, CcA, CcBE, CcE, CcNE, CcAE, CcB, 0, 0, 0, 0, CcG, CcLE, CcGE, CcL};
      std::swap(first, n);
      cc = Swap[cc & 15];
    }
    if (first <= 0 || info[first].k != Lin || !n || (n > 0 && in[n]) || f.tmp[first].cls != k || (n > 0 && f.tmp[n].cls != k && k == L)) return false;
    int64_t step = info[first].coef;
    if (step <= 0 || (step & (step - 1)) || (k == W && step != 1)) return false;
    if (cc != CcL && cc != CcLE && cc != CcB && cc != CcBE && !(cc == CcNE && k == L)) return false;
    sgn = cc == CcL || cc == CcLE;

    for (int32_t b : body)
      for (const Ins &i : f.blk[b].ins)
        if (!classify(i)) return false;
    if (acc.empty()) return false;
    bool writes = false;
    for (const Acc &a : acc) writes = writes || a.store;
    if (!writes && red.empty()) return false;
    for (size_t i = 0; i < red.size(); i++)
      if (red[i].cur != latch[i] || red[i].op == Nop) return false;
    Ref i0 = 0;
    for (Ind &d : ind)
      if (d.phi == first) i0 = d.init;
    vs = opt.avx ? 32 : 16;
    if (f.isnum(i0) && f.isnum(n) && (f.num(n) - f.num(i0)) / step < vs / esz) vs = 16;   // (a short loop)
    // the accesses that meet
    std::vector<std::pair<Ref, Ref>> pairs;
    for (size_t x = 0; x < acc.size(); x++)
      for (size_t y = 0; y < acc.size(); y++) {
        if (!acc[x].store || x == y || (acc[y].store && y < x)) continue;
        if (acc[x].root == acc[y].root) {
          int64_t d = acc[y].off - acc[x].off;
          if (d != 0 && d < 16 && d > -16) return false;
          if (d != 0 && d < 32 && d > -32) vs = 16;
          continue;
        }
        std::pair<Ref, Ref> p{acc[x].at, acc[y].at};
        if (std::find(pairs.begin(), pairs.end(), p) == pairs.end()) pairs.push_back(p);
      }
    if (pairs.size() > 8) return false;

    int64_t vf = vs / esz;
    vc = vs == 32 ? Y : X;
    int32_t N = newblk(), C = newblk();
    Q = newblk(), V = newblk();
    int32_t R = newblk();
    if (vc == Y) f.blk[Q].wide = f.blk[V].wide = f.blk[R].wide = H + 1, f.blk[R].zero = true;
    auto to = [&](int32_t b, Ref c, int32_t s1, int32_t s2) {
      f.blk[b].jt = Jnz, f.blk[b].jarg = c, f.blk[b].s1 = s1, f.blk[b].s2 = s2;
    };
    // N
    if (f.blk[P].s1 == H) f.blk[P].s1 = N;
    if (f.blk[P].s2 == H) f.blk[P].s2 = N;
    for (int32_t &t : f.blk[P].tab)
      if (t == H) t = N;
    at = N;
    to(N, test(cc, k, i0, n), C, H);
    // C
    at = C;
    Map mc(f.tmp.size(), 0);
    for (Ind &d : ind) {
      d.x0 = d.cls == L ? d.init : ext(d.init, L, sgn);
      if (d.x0 > 0 && f.tmp[d.x0].cls == W) d.x0 = ext(d.x0, L, sgn);
      mc[d.phi] = d.x0;
      if (d.phi == first) i0 = d.x0;
    }
    Ref trip = op(Sub, L, k == L ? n : ext(n, L, sgn), i0), ok = 0;
    if (int sh = __builtin_ctzll((uint64_t)step)) {
      if (cc == CcNE) ok = test(CcE, L, op(And, L, trip, f.number(step - 1)), f.number(0));
      else if (cc == CcL || cc == CcB) trip = op(Add, L, trip, f.number(-1));
      trip = op(Shr, L, trip, f.number(sh));
      if (cc != CcNE) trip = op(Add, L, trip, f.number(1));
    } else if (cc == CcLE || cc == CcBE) trip = op(Add, L, trip, f.number(1));
    Ref vt = op(And, L, trip, f.number(-vf));
    auto both = [&](Ref t) { ok = ok ? op(And, W, ok, t) : t; };
    both(test(CcNE, L, vt, f.number(0)));
    if (!pairs.empty()) {
      // [x, x + len) and [y, y + len) are apart when y - x + len - 1 is not below 2 * len - 1, without a sign
      Ref less = op(Add, L, op(Mul, L, vt, f.number(esz)), f.number(-1)), most = op(Add, L, op(Shl, L, vt, f.number(esz == 4 ? 3 : 4)), f.number(-1));
      for (auto &p : pairs) {
        Ref x = clone(p.first, mc), y = clone(p.second, mc);
        both(test(CcAE, L, op(Add, L, op(Sub, L, y, x), less), most));
      }
    }
    to(C, ok, Q, H);
    // Q and V
    f.blk[Q].jt = Jjmp;
    f.blk[Q].s1 = V;
    size_t was = f.tmp.size();
    mv.assign(was, 0);
    lane.assign(was, 0);
    for (Ind &d : ind) mv[d.phi] = d.x = f.newtmp(L);
    Ref cnt = f.newtmp(L);
    at = Q;
    for (Redn &d : red) {
      d.v0 = d.op == And ? vconst(~0ull, ~0ull) : vconst(0, 0);
      d.v = f.newtmp(vc);
      f.blk[V].phi.push_back({d.v, vc, {Q, V}, {d.v0, 0}});
    }
    at = V;
    for (int32_t b : body)
      for (size_t i = 0; i < f.blk[b].ins.size(); i++) {
        Ins x = f.blk[b].ins[i];
        loc = x.loc;
        build(x);
      }
    loc = f.blk[H].loc;
    for (size_t i = 0; i < red.size(); i++) f.blk[V].phi[i].arg[1] = red[i].v;
    for (Ind &d : ind) {
      d.x2 = op(Add, L, d.x, f.number(d.step * vf));
      f.blk[V].phi.push_back({d.x, L, {Q, V}, {d.x0, d.x2}});
    }
    Ref c2 = op(Add, L, cnt, f.number(-vf));   // (counts down to 0)
    f.blk[V].phi.push_back({cnt, L, {Q, V}, {vt, c2}});
    to(V, test(CcNE, L, c2, f.number(0)), V, R);
    // R
    at = R;
    for (Redn &d : red) {
      uint8_t o = d.op == Add ? VAdd : d.op == And ? VAnd : d.op == Or ? VOr : VXor;
      Ref v = d.v;
      vc = X;
      if (vs == 32) v = vec(o, d.cls, vec(VHalf, W, v), vec(VHalf, W, v, 0, 1));
      v = vec(o, d.cls, v, vec(VShuf, W, v, 0, 0xee));
      if (esz == 4) v = vec(o, d.cls, v, vec(VShuf, W, v, 0, 0x55));
      d.end = op(d.op, d.cls, vec(VLow, d.cls, v), d.init);
    }
    for (Ind &d : ind) d.end = d.cls == L ? d.x2 : ext(d.x2, W, false);
    f.blk[R].jt = Jjmp;
    f.blk[R].s1 = H;
    // H
    for (Phi &p : f.blk[H].phi) {
      size_t q = p.blk[0] == T ? 1 : 0;
      Ref init = p.arg[q], end = 0;
      for (Ind &d : ind)
        if (d.phi == p.to) end = d.end;
      for (Redn &d : red)
        if (d.phi == p.to) end = d.end;
      p.blk[q] = N;
      p.blk.push_back(C), p.arg.push_back(init);
      p.blk.push_back(R), p.arg.push_back(end);
    }
    return true;
  }
};

}  // namespace

bool vectorize(Fn &f, const Options &opt) {
  if (!opt.vec || opt.nofp) return false;
  Vectorizer v(f, opt);
  bool any = false;
  std::vector<int32_t> h;
  for (int32_t b : f.order)
    if (f.blk[b].loop == b) h.push_back(b);
  for (int32_t b : h) any = v.loop(b) || any;
  return any;
}

}  // namespace cg
