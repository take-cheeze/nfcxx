// The control flow graph, and the simplifications of the SSA form before the instruction selection: constants, copies, values computed
// twice, multiplications and divisions by constants, and small branches as conditional moves. (scripts/pathb-egraph.rb has done most of what
// can be done on the program's own operations; what is here is mainly what the emitter's IL adds: address arithmetic, extensions, copies.)
#include <algorithm>
#include <map>
#include <unordered_map>

#include "ir.h"

namespace cg {

// Reachable blocks, their order, predecessors, dominators and loops. The order keeps loops together and puts what only
// ends in a trap last.
void build_cfg(Fn &f) {
  size_t n = f.blk.size();
  std::vector<int32_t> post, state(n, 0);
  struct Fr {
    int32_t b;
    std::vector<int32_t> s;
    size_t i;
  };
  auto walk = [&](bool byloop) {
    post.clear();
    std::fill(state.begin(), state.end(), 0);
    std::vector<Fr> st;
    auto push = [&](int32_t b) {
      state[b] = 1;
      Fr r{b, {}, 0};
      f.blk[b].succs([&](int32_t s) { r.s.push_back(s); });
      if (byloop)   // the last one visited comes first in the order
        std::stable_sort(r.s.begin(), r.s.end(), [&](int32_t x, int32_t y) {
          const Blk &p = f.blk[x], &q = f.blk[y];
          if (p.cold != q.cold) return p.cold;
          return p.depth < q.depth;
        });
      else std::reverse(r.s.begin(), r.s.end());
      st.push_back(std::move(r));
    };
    push(0);
    while (!st.empty()) {
      Fr &r = st.back();
      if (r.i < r.s.size()) {
        int32_t s = r.s[r.i++];
        if (!state[s]) push(s);
      } else {
        post.push_back(r.b);
        st.pop_back();
      }
    }
    f.order.assign(post.rbegin(), post.rend());
    for (size_t i = 0; i < n; i++) f.blk[i].rpo = -1;
    for (size_t i = 0; i < f.order.size(); i++) f.blk[f.order[i]].rpo = (int32_t)i;
  };
  walk(false);
  for (Blk &b : f.blk) b.pred.clear();
  for (int32_t b : f.order) f.blk[b].succs([&](int32_t s) {
    auto &p = f.blk[s].pred;
    if (std::find(p.begin(), p.end(), b) == p.end()) p.push_back(b);
  });
  // the phis' arguments of blocks that are not reached go
  for (int32_t b : f.order)
    for (Phi &ph : f.blk[b].phi) {
      size_t k = 0;
      for (size_t i = 0; i < ph.blk.size(); i++)
        if (f.blk[ph.blk[i]].rpo >= 0) {
          ph.blk[k] = ph.blk[i];
          ph.arg[k++] = ph.arg[i];
        }
      ph.blk.resize(k);
      ph.arg.resize(k);
      if (k != f.blk[b].pred.size()) throw Error{"a phi without an argument for each predecessor"};
    }
  // dominators
  for (Blk &b : f.blk) b.idom = -1;
  f.blk[0].idom = 0;
  for (bool ch = true; ch;) {
    ch = false;
    for (int32_t b : f.order) {
      if (b == 0) continue;
      int32_t d = -1;
      for (int32_t p : f.blk[b].pred) {
        if (f.blk[p].idom < 0) continue;
        if (d < 0) d = p;
        else {
          int32_t x = p;
          while (x != d) {
            while (f.blk[x].rpo > f.blk[d].rpo) x = f.blk[x].idom;
            while (f.blk[d].rpo > f.blk[x].rpo) d = f.blk[d].idom;
          }
        }
      }
      if (f.blk[b].idom != d) {
        f.blk[b].idom = d;
        ch = true;
      }
    }
  }
  {   // numbers of a walk of the dominator tree: a dominates b when b's interval is in a's
    std::vector<std::vector<int32_t>> kid(n);
    for (int32_t b : f.order)
      if (b) kid[f.blk[b].idom].push_back(b);
    std::vector<std::pair<int32_t, size_t>> st{{0, 0}};
    int32_t c = 0;
    f.blk[0].dpre = c++;
    while (!st.empty()) {
      auto &[b, i] = st.back();
      if (i < kid[b].size()) {
        int32_t k = kid[b][i++];
        f.blk[k].dpre = c++;
        st.push_back({k, 0});
      } else {
        f.blk[b].dpost = c;
        st.pop_back();
      }
    }
  }
  auto dom = [&](int32_t a, int32_t b) { return f.blk[a].dpre <= f.blk[b].dpre && f.blk[b].dpre < f.blk[a].dpost; };
  // natural loops: the innermost header and the depth of each block
  for (Blk &b : f.blk) b.depth = 0, b.loop = -1;
  std::vector<int32_t> work, mark(n, -1), size(n, 0);
  for (size_t i = 0; i < f.order.size(); i++) {   // (outer headers come first)
    int32_t h = f.order[i];
    work.clear();
    for (int32_t p : f.blk[h].pred)
      if (dom(h, p)) work.push_back(p);
    if (work.empty()) continue;
    mark[h] = h;
    f.blk[h].depth++;
    f.blk[h].loop = h;
    while (!work.empty()) {
      int32_t b = work.back();
      work.pop_back();
      if (mark[b] == h) continue;
      mark[b] = h;
      f.blk[b].depth++;
      f.blk[b].loop = h;
      for (int32_t p : f.blk[b].pred) work.push_back(p);
    }
  }
  for (size_t i = f.order.size(); i-- > 0;) {   // blocks that only lead to a trap
    Blk &b = f.blk[f.order[i]];
    b.cold = b.rare || b.jt == Jhlt || (b.jt == Jjmp && f.blk[b.s1].cold);
  }
  for (int32_t b : f.order) {   // and those that only an exception leads to
    bool c = b != 0;
    for (int32_t p : f.blk[b].pred) c = c && f.blk[p].cold;
    if (c || f.blk[b].pad >= 0) f.blk[b].cold = true;
  }
  walk(true);
}

// Adds to Fn::again those with one definition that does not come before each use (on some way there is none, and any value will do).
static void astray(Fn &f) {
  for (int32_t b : f.order) {
    const Blk &k = f.blk[b];
    auto use = [&](Ref r, int32_t in, int32_t at) {   // at the instruction AT of the block IN, or its end
      if (r <= 0) return;
      const Tmp &t = f.tmp[r];
      if (t.blk == in ? t.ins < at : f.blk[t.blk].rpo >= 0 && f.blk[t.blk].dpre <= f.blk[in].dpre && f.blk[in].dpre < f.blk[t.blk].dpost) return;
      f.again.push_back(r);
    };
    for (const Phi &p : k.phi)
      for (size_t i = 0; i < p.arg.size(); i++) use(p.arg[i], p.blk[i], INT32_MAX);
    for (size_t i = 0; i < k.ins.size(); i++) {
      use(k.ins[i].a, b, (int32_t)i);
      use(k.ins[i].b, b, (int32_t)i);
      if (k.ins[i].op != Call) continue;
      const CallInfo &c = f.calls[k.ins[i].aux];
      use(c.env, b, (int32_t)i);
      for (const Arg &a : c.args) use(a.r, b, (int32_t)i);
    }
    use(k.jarg, b, INT32_MAX);
  }
}

// Phis for the temporaries that the IL defines more than once (the emitter's has none; hand-written IL does). One at each join where the
// value is live: the optimizer takes the needless ones out.
void make_ssa(Fn &f) {
  astray(f);
  if (f.again.empty()) return;
  std::sort(f.again.begin(), f.again.end());
  f.again.erase(std::unique(f.again.begin(), f.again.end()), f.again.end());
  size_t n = f.blk.size();
  auto uses = [&](Ins &i, auto fn) {
    fn(i.a);
    fn(i.b);
    if (i.op == Call) {
      fn(f.calls[i.aux].env);
      for (Arg &a : f.calls[i.aux].args) fn(a.r);
    }
  };
  for (Ref v : f.again) {
    uint8_t cls = f.tmp[v].cls;
    std::vector<char> up(n, 0), def(n, 0), livein(n, 0);
    for (int32_t b : f.order) {
      bool d = false;
      for (Phi &p : f.blk[b].phi) d = d || p.to == v;
      if (b == 0)
        for (Param &p : f.params) d = d || p.r == v;
      for (Ins &i : f.blk[b].ins) {
        uses(i, [&](Ref &r) { if (r == v && !d) up[b] = 1; });
        d = d || i.to == v;
      }
      if (f.blk[b].jarg == v && !d) up[b] = 1;
      def[b] = d;
    }
    std::vector<int32_t> work;
    auto live = [&](int32_t b) {
      if (!livein[b]) livein[b] = 1, work.push_back(b);
    };
    for (int32_t b : f.order) {
      if (up[b]) live(b);
      for (Phi &p : f.blk[b].phi)
        for (size_t k = 0; k < p.arg.size(); k++)
          if (p.arg[k] == v && !def[p.blk[k]]) live(p.blk[k]);
    }
    while (!work.empty()) {
      int32_t b = work.back();
      work.pop_back();
      for (int32_t p : f.blk[b].pred)
        if (!def[p]) live(p);
    }
    std::vector<Ref> in(n, 0), out(n, 0);
    for (int32_t b : f.order)
      if (livein[b] && f.blk[b].pred.size() > 1) {
        in[b] = f.newtmp(cls);
        f.tmp[in[b]].blk = b;
      }
    for (int32_t b : f.order) {   // (the dominators first)
      Blk &k = f.blk[b];
      Ref c = in[b] ? in[b] : b && livein[b] ? out[f.blk[b].idom] : 0;
      // (not defined on this path: any value will do)
      if (!c) c = f.number(0);
      auto fresh = [&](Ref &r, int32_t at) {
        r = f.newtmp(cls);
        f.tmp[r].blk = b;
        f.tmp[r].ins = at;
        c = r;
      };
      if (b == 0)
        for (Param &p : f.params)
          if (p.r == v) fresh(p.r, -1);
      for (Phi &p : k.phi)
        if (p.to == v) fresh(p.to, -1);
      for (size_t i = 0; i < k.ins.size(); i++) {
        uses(k.ins[i], [&](Ref &r) { if (r == v) r = c; });
        if (k.ins[i].to == v) fresh(k.ins[i].to, (int32_t)i);
      }
      if (k.jarg == v) k.jarg = c;
      out[b] = c;
    }
    for (int32_t b : f.order) {
      for (Phi &p : f.blk[b].phi)
        for (size_t k = 0; k < p.arg.size(); k++)
          if (p.arg[k] == v) p.arg[k] = out[p.blk[k]];
      if (in[b]) {
        Phi p{in[b], cls, {}, {}};
        for (int32_t q : f.blk[b].pred) p.blk.push_back(q), p.arg.push_back(out[q]);
        f.blk[b].phi.push_back(std::move(p));
      }
    }
  }
  f.again.clear();
}

void count_uses(Fn &f) {
  for (Tmp &t : f.tmp) t.nuse = 0;
  auto u = [&](Ref r) {
    if (r > 0) f.tmp[r].nuse++;
  };
  for (int32_t b : f.order) {
    Blk &k = f.blk[b];
    for (Phi &p : k.phi)
      for (Ref r : p.arg) u(r);
    for (Ins &i : k.ins) {
      if (i.op == Nop) continue;
      u(i.a);
      u(i.b);
      if (i.op == Call) {
        CallInfo &c = f.calls[i.aux];
        u(c.env);
        for (Arg &a : c.args) u(a.r);
      } else if (i.op == Select || i.op == Maskstore) {
        u(i.aux);
      }
    }
    u(k.jarg);
  }
}

namespace {

int64_t trunc(int64_t v, uint8_t c) { return c == W ? (int64_t)(int32_t)v : v; }

void place(Fn &f);

struct Opt {
  const Module *const m;   // null: no aggregate is looked at (Arg::parts)
  Fn &f;
  std::vector<Ref> rep;   // what a temporary is replaced by (0: itself)
  const uint8_t P;        // the class of an address
  Opt(Fn &fn, uint8_t p, const Module *mod = nullptr) : m(mod), f(fn), rep(fn.tmp.size(), 0), P(p) {}

  Ref find(Ref r) {
    while (r > 0 && r < (Ref)rep.size() && rep[r]) r = rep[r];
    return r;
  }
  // The same for a use of class c. A temporary of class w stands for its 32 bits extended with zeros where it is used as
  // a long (an extuw of it may have been dropped), and constants of class w are kept with their sign extended.
  Ref find(Ref r, uint8_t c) {
    bool w = false;
    for (; r > 0; r = rep[r]) {
      w = w || f.tmp[r].cls == W;
      if (r >= (Ref)rep.size() || !rep[r]) return r;
    }
    if (w && c == L && r < 0 && f.isnum(r) && f.num(r) != (int64_t)(uint32_t)f.num(r)) return f.number((int64_t)(uint32_t)f.num(r));
    return r;
  }
  // The class that I uses its first (or second) operand with.
  uint8_t uclass(const Ins &i, bool second) {
    switch (i.op) {
      case Store: return second ? P : i.size == 8 ? L : W;
      case Load: case Vload: case Blit: case Xadd: case Cmpxchg0: return second ? i.cls : P;
      case Maskload: return second ? X : P;
      case Maskstore: return second ? P : X;
      case Ext: return W;
      case Sar: case Shr: case Shl: return second ? W : i.cls;
      case Vec: return i.cc == VConst ? (uint8_t)L : i.cc == VBcast ? i.acls : i.cc == VGather && second ? P : (uint8_t)X;
      case Cmp: case Exts: case Truncd: case Ftosi: case Ftoui: case Sitof: case Uitof: return i.acls;
    }
    return i.cls;
  }
  Ins *def(Ref r) {
    if (r <= 0) return nullptr;
    Tmp &t = f.tmp[r];
    return t.ins >= 0 ? &f.blk[t.blk].ins[t.ins] : nullptr;
  }
  bool pow2(int64_t v, int *k) {
    if (v <= 0 || (v & (v - 1))) return false;
    *k = __builtin_ctzll((uint64_t)v);
    return true;
  }
  // The low bits that the value of r may have set, as a mask of 64 (an upper bound).
  uint64_t bits(Ref r, int depth = 0) {
    if (r < 0) return f.isnum(r) ? (uint64_t)f.num(r) : ~0ull;
    Ins *d = def(r);
    if (!d || depth > 4) return ~0ull;
    switch (d->op) {
      case Cmp: return 1;
      case Bsf: return 63;
      case Load: return d->sign && !(d->cls == W && d->size == 4) ? (d->cls == W ? 0xffffffffull : ~0ull) : d->size == 8 ? ~0ull : (1ull << (8 * d->size)) - 1;
      case Ext: {
        uint64_t m = d->size == 8 ? ~0ull : (1ull << (8 * d->size)) - 1, x = bits(d->a, depth + 1);
        if (!d->sign) return x & m;
        if (!(x & ((m >> 1) + 1))) return x & m;   // the sign bit is zero
        return d->cls == W ? 0xffffffffull : ~0ull;
      }
      case And: {
        uint64_t x = bits(d->a, depth + 1) & bits(d->b, depth + 1);
        return d->cls == W ? x & 0xffffffffull : x;
      }
      case Or: case Xor: {
        uint64_t x = bits(d->a, depth + 1) | bits(d->b, depth + 1);
        return d->cls == W ? x & 0xffffffffull : x;
      }
      case Shr:
        if (f.isnum(d->b)) {
          uint64_t x = bits(d->a, depth + 1);
          if (d->cls == W) return (x & 0xffffffffull) >> (f.num(d->b) & 31);
          return x >> (f.num(d->b) & 63);
        }
        break;
      case Shl: case Mul: {
        int k = 0;
        if (!f.isnum(d->b) || (d->op == Mul && !pow2(f.num(d->b), &k))) break;
        if (d->op == Shl) k = (int)(f.num(d->b) & (d->cls == W ? 31 : 63));
        const uint64_t x = bits(d->a, depth + 1), all = d->cls == W ? 0xffffffffull : ~0ull;
        return (x & all) <= all >> k ? (x & all) << k : all;
      }
      case Add: case Sub: case Neg: case Sar: case Div: case Rem: case Udiv: case Urem: case Xadd: break;
      default: return ~0ull;
    }
    return d->cls == W ? 0xffffffffull : ~0ull;
  }

  bool eval(const Ins &i, int64_t a, int64_t b, int64_t *r) {
    uint8_t c = i.op == Cmp ? i.acls : i.cls;
    if (i.op != Ext && isfp(c)) return false;
    bool w = c == W;
    int64_t sa = trunc(a, c), sb = trunc(b, c);
    uint64_t ua = w ? (uint32_t)a : (uint64_t)a, ub = w ? (uint32_t)b : (uint64_t)b;
    int sh = (int)(b & (w ? 31 : 63));
    uint64_t v;
    switch (i.op) {
      case Add: v = ua + ub; break;
      case Sub: v = ua - ub; break;
      case Mul: v = ua * ub; break;
      case And: v = ua & ub; break;
      case Or: v = ua | ub; break;
      case Xor: v = ua ^ ub; break;
      case Neg: v = 0 - ua; break;
      case Bsf:
        if (!ua) return false;
        v = (uint64_t)__builtin_ctzll(ua);
        break;
      case Mulh:
        if (!w) return false;
        v = i.sign ? (uint64_t)((sa * sb) >> 32) : (ua * ub) >> 32;
        break;
      case Shl: v = ua << sh; break;
      case Shr: v = ua >> sh; break;
      case Sar: v = (uint64_t)(sa >> sh); break;
      case Div: case Rem:
        if (sb == 0 || (sb == -1 && sa == (w ? INT32_MIN : INT64_MIN))) return false;
        v = (uint64_t)(i.op == Div ? sa / sb : sa % sb);
        break;
      case Udiv: case Urem:
        if (ub == 0) return false;
        v = i.op == Udiv ? ua / ub : ua % ub;
        break;
      case Ext:
        switch (i.size) {
          case 1: v = i.sign ? (uint64_t)(int64_t)(int8_t)a : (uint8_t)a; break;
          case 2: v = i.sign ? (uint64_t)(int64_t)(int16_t)a : (uint16_t)a; break;
          default: v = i.sign ? (uint64_t)(int64_t)(int32_t)a : (uint32_t)a; break;
        }
        break;
      case Cmp:
        switch (i.cc) {
          case CcE: v = ua == ub; break;
          case CcNE: v = ua != ub; break;
          case CcGE: v = sa >= sb; break;
          case CcG: v = sa > sb; break;
          case CcLE: v = sa <= sb; break;
          case CcL: v = sa < sb; break;
          case CcAE: v = ua >= ub; break;
          case CcA: v = ua > ub; break;
          case CcBE: v = ua <= ub; break;
          case CcB: v = ua < ub; break;
          default: return false;
        }
        break;
      default: return false;
    }
    *r = trunc((int64_t)v, i.cls);
    return true;
  }
  static uint8_t swapcc(uint8_t cc) {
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

  // Simplifies I (its operands are done); returns what its result is, when that is an operand or a constant.
  Ref simplify(Ins &i) {
    if (i.op == Vec || i.op == Select) return 0;
    if (i.op == Copy) {
      // (a w copy of an l value is the l value: a use of class w reads its low half)
      if (i.a > 0 && isfp(f.tmp[i.a].cls) != isfp(i.cls)) return 0;
      return i.a;
    }
    bool na = f.isnum(i.a), nb = f.isnum(i.b);
    if (na && (nb || i.op == Neg || i.op == Ext || i.op == Bsf)) {
      int64_t v;
      if (eval(i, f.num(i.a), nb ? f.num(i.b) : 0, &v)) return f.number(v);
    }
    if (na && (i.op == Sitof || i.op == Uitof)) {
      const int64_t raw = f.num(i.a);
      // Only fold integers represented exactly in the target float format (exact in all IEEE-754 rounding modes).
      const uint64_t lim = i.cls == D ? (1ull << 53) : (1ull << 24);
      if (i.op == Sitof) {
        const int64_t a = i.acls == W ? (int64_t)(int32_t)raw : raw;
        const uint64_t mag = a < 0 ? 0ull - (uint64_t)a : (uint64_t)a;
        if (mag <= lim) {
          if (i.cls == D) {
            double d = (double)a;
            uint64_t bits = 0;
            memcpy(&bits, &d, 8);
            return f.number((int64_t)bits);
          }
          float s = (float)a;
          uint32_t bits = 0;
          memcpy(&bits, &s, 4);
          return f.number((int64_t)bits);
        }
      } else {
        const uint64_t a = i.acls == W ? (uint64_t)(uint32_t)raw : (uint64_t)raw;
        if (a <= lim) {
          if (i.cls == D) {
            double d = (double)a;
            uint64_t bits = 0;
            memcpy(&bits, &d, 8);
            return f.number((int64_t)bits);
          }
          float s = (float)a;
          uint32_t bits = 0;
          memcpy(&bits, &s, 4);
          return f.number((int64_t)bits);
        }
      }
    }
    if (i.op != Cmp && i.op != Ext && isfp(i.cls)) return 0;
    if ((i.op == Ftosi || i.op == Ftoui) && i.acls == D)   // (a float as a double has its value)
      if (Ins *d = def(i.a); d && d->op == Exts && d->a > 0 && P == L) i.a = d->a, i.acls = S;
    switch (i.op) {
      case Add: case Mul: case And: case Or: case Xor:
        if (na && !nb) {
          std::swap(i.a, i.b);
          std::swap(na, nb);
        }
        break;
      case Cmp:
        if (isfp(i.acls)) return 0;
        if (na && !nb) {
          std::swap(i.a, i.b);
          std::swap(na, nb);
          i.cc = swapcc(i.cc);
        }
        break;
    }
    int64_t k = nb ? trunc(f.num(i.b), i.op == Cmp ? i.acls : i.cls) : 0;
    int sh;
    switch (i.op) {
      case Sub:
        if (i.a == i.b && i.a > 0) return f.number(0);
        if (!nb || k == INT64_MIN) {
          if (na && f.num(i.a) == 0) {
            i.op = Neg;
            i.a = i.b;
            i.b = 0;
          }
          return 0;
        }
        i.op = Add;
        i.b = f.number(k = trunc(-k, i.cls));
        // fall through
      case Add:
        if (nb && k == 0) return width(i, i.a);
        if (nb) {
          if (Ins *d = def(i.a); d && d->op == Add && d->cls == i.cls && f.isnum(d->b)) {
            i.a = d->a;
            k = trunc((int64_t)((uint64_t)k + (uint64_t)f.num(d->b)), i.cls);
            i.b = f.number(k);
            if (k == 0) return width(i, i.a);
          } else if (i.a < 0 && f.con[~i.a].sym >= 0 && !f.con[~i.a].thread) {
            Con c = f.con[~i.a];
            c.v += k;
            if (!c.ext && c.v > -(1 << 24) && c.v < (1 << 24)) return f.addcon(c);
          }
        }
        return 0;
      case Mul:
        if (!nb) return 0;
        if (k == 0) return f.number(0);
        if (k == 1) return width(i, i.a);
        if (k == -1) {
          i.op = Neg;
          i.b = 0;
          return 0;
        }
        if (pow2(k, &sh)) {
          i.op = Shl;
          i.b = f.number(sh);
        }
        return 0;
      case Shl: case Shr: case Sar:
        if (nb && (k & (i.cls == W ? 31 : 63)) == 0) return width(i, i.a);
        // every bit that could be set is shifted out (the sign that a signed division by a constant adds, of a value that is not negative)
        if (nb && i.op != Shl && i.cls == W && ((bits(i.a) & 0xffffffffull) >> (k & 31)) == 0) return f.number(0);
        return 0;
      case And: {
        if (!nb) return i.a == i.b ? width(i, i.a) : 0;
        if (k == 0) return f.number(0);
        uint64_t m = i.cls == W ? 0xffffffffull : ~0ull;
        if ((bits(i.a) & m & ~(uint64_t)k) == 0) return width(i, i.a);
        // (x & c1) & c2
        if (Ins *d = def(i.a); d && d->op == And && d->cls == i.cls && d->a > 0 && f.isnum(d->b)) {
          i.a = d->a;
          i.b = f.number(trunc(k & f.num(d->b), i.cls));
        }
        return 0;
      }
      case Or: case Xor:
        if (nb && k == 0) return width(i, i.a);
        if (i.a == i.b && i.a > 0) return i.op == Or ? width(i, i.a) : f.number(0);
        return 0;
      case Udiv:
        if (nb && pow2(i.cls == W ? (int64_t)(uint32_t)k : k, &sh)) {
          i.op = Shr;
          i.b = f.number(sh);
          return sh ? 0 : width(i, i.a);
        }
        return 0;
      case Urem:
        if (nb && pow2(i.cls == W ? (int64_t)(uint32_t)k : k, &sh)) {
          i.op = And;
          i.b = f.number(trunc(k - 1, i.cls));
          return sh ? 0 : f.number(0);
        }
        return 0;
      case Mulh: return nb && k == 0 ? f.number(0) : 0;
      case Div:
        if (nb && k == 1) return width(i, i.a);
        return 0;
      case Ext: {
        uint64_t x = bits(i.a), m = (1ull << (8 * i.size)) - 1;
        if (i.size == 4 && i.cls == W) return width(i, i.a);
        // A W value is sign-extended in its register, and bits() caps such a source at
        // 0xffffffff, so the no-high-bits test below would fold a zero-extension that is
        // not a no-op: only fold it when the sign bit is known clear (then the two
        // extensions agree) or the source is not a W value.
        if (i.sign ? (x & ~(m >> 1)) == 0
                   : (x & ~m) == 0 && (i.a < 0 || f.tmp[i.a].cls != W || !(x & (1ull << (8 * i.size - 1))))) return i.a;
        // the extension of a load that nothing else reads is the load's own
        return 0;
      }
      case Cmp: {
        if (!nb) {
          if (i.a == i.b) return f.number(i.cc == CcE || i.cc == CcGE || i.cc == CcLE || i.cc == CcAE || i.cc == CcBE);
          return 0;
        }
        // a comparison of a comparison with 0 or 1
        if (Ins *d = def(i.a); d && d->op == Cmp && (i.cc == CcE || i.cc == CcNE) && (k == 0 || k == 1)) {
          if ((i.cc == CcNE) == (k == 0)) return i.a;
          i.a = d->a;
          i.b = d->b;
          i.acls = d->acls;
          i.cc = isfp(d->acls) && d->cc < CcFE && d->cc != CcP && d->cc != CcNP ? 0xff : invert(d->cc);
          if (i.cc == 0xff) {   // (not an ordered comparison: no single one is its opposite)
            i.a = d->to;
            i.b = f.number(k);
            i.acls = d->cls;
            i.cc = CcE;
            if (k == 1) i.b = f.number(0);
          }
          return 0;
        }
        // a value that has one bit or none, against that bit: against 0, which is no number to load (a tag's test)
        if ((i.cc == CcE || i.cc == CcNE) && k > 0 && !(k & (k - 1)) && !isfp(i.acls) && !(bits(i.a) & ~(uint64_t)k))
          i.cc = i.cc == CcE ? CcNE : CcE, i.b = f.number(k = 0);
        if (i.cc == CcB || i.cc == CcAE || i.cc == CcA || i.cc == CcBE)   // (the check of a shift count: ((x & 3) * 8) < 32)
          if (const uint64_t u = i.acls == W ? (uint32_t)k : (uint64_t)k; !isfp(i.acls) && (i.cc == CcB || i.cc == CcAE ? bits(i.a) < u : bits(i.a) <= u))
            return f.number(i.cc == CcB || i.cc == CcBE);
        if (i.cc == CcB && k == 0) return f.number(0);
        if (i.cc == CcAE && k == 0) return f.number(1);
        if (i.cc == CcA && k == 0) i.cc = CcNE;
        if (i.cc == CcBE && k == 0) i.cc = CcE;
        if (i.cc == CcB && k == 1) i.cc = CcE, i.b = f.number(k = 0);
        if (i.cc == CcAE && k == 1) i.cc = CcNE, i.b = f.number(k = 0);
        // the one bit that a value may have (x & 8 == 8): against 0, which needs no constant and is a test of x
        if (i.cc == CcE || i.cc == CcNE) {
          uint64_t m = i.acls == W ? 0xffffffffull : ~0ull, bit = (uint64_t)k & m;
          if (bit && !(bit & (bit - 1)) && (bits(i.a) & m & ~bit) == 0) {
            i.cc = i.cc == CcE ? CcNE : CcE;
            i.b = f.number(k = 0);
          }
        }
        // an extended value against a constant that the narrow one can have
        if (Ins *d = def(i.a); d && d->op == Ext && d->size == 4 && i.acls == L && d->a > 0) {
          bool eq = i.cc == CcE || i.cc == CcNE, sg = i.cc >= CcL && i.cc <= CcG;
          if (d->sign ? k == (int32_t)k && (eq || sg) : k == (int64_t)(uint32_t)k && (eq || !sg)) {
            i.a = d->a;
            i.acls = W;
            i.b = f.number((int32_t)k);
          }
        }
        return 0;
      }
    }
    return 0;
  }
  // (a w operation on an l value truncates it, which the uses of the result may rely on: only for a value that is as wide)
  Ref width(const Ins &i, Ref r) { return i.cls == W && r > 0 && f.tmp[r].cls != W ? 0 : r; }

  // The values computed twice.
  struct Ent {
    uint64_t key;
    Ref a, b, to;
    int32_t next, aux;
  };
  std::vector<Ent> ents;
  std::vector<int32_t> table;

  // What memory holds: SIZE bytes at ROOT + off are the low ones of a value, which a store or a load of them left. The root is
  // a temporary, or a symbol (negative). A volatile access is a call.
  struct Held {
    int64_t off = 0;
    Ref root, val;
    uint8_t size, cls;
    bool store;                          // a store left it
    bool operator==(const Held &o) const { return off == o.off && root == o.root && val == o.val && size == o.size && cls == o.cls && store == o.store; }
  };
  struct JoinHeld {
    int64_t off = 0;
    Ref root, v0, v1;
    uint8_t size, cls;
  };
  // What some of a block's predecessors leave at a place and others do not (v: by predecessor, 0 where it is not known): a load of
  // it in the block is then read at the end of those that do not know it, and is a phi (`forward`).
  // It stays so down the blocks that have one predecessor, while nothing writes there: HOME is the block where the ways met, which
  // gets the phi. (A read at the end of a way that never gets to the load is one of a local, which is always there.)
  struct PartHeld {
    int64_t off = 0;
    Ref root;
    uint8_t size, cls;
    std::vector<Ref> v;
    int32_t home = -1;
  };
  std::vector<std::vector<PartHeld>> pheld;   // at the end of each block
  struct Made {
    int32_t home;
    int64_t off;
    Ref root, to;
    uint8_t size, cls;
  };
  std::vector<Made> made;
  std::vector<std::vector<Held>> held;   // at the end of each block
  std::vector<Held> now;
  std::vector<JoinHeld> jnow;
  std::vector<PartHeld> pnow;
  // of an alloc: its address is used for more than loads and stores; the memory is read
  std::vector<char> escaped, isread;

  bool where(Ref r, Ref *root, int64_t *off) {
    *off = 0;
    for (r = find(r); r > 0; r = find(r)) {
      Ins *d = def(r);
      if (d && d->op == Copy && d->cls == P) {   // (in a loop that is looked at before its turn: `around`)
        r = d->a;
        continue;
      }
      if (!d || d->op != Add || d->cls != P || !f.isnum(find(d->b))) break;
      *off += f.num(find(d->b));
      r = d->a;
    }
    if (r < 0) {
      const Con &c = f.con[~r];
      if (c.sym < 0) return false;
      *off += c.v;
      r = -(Ref)c.sym - 1;
    }
    if (P == W) *off = (int32_t)*off;
    *root = r;
    return r != 0;
  }
  bool local(Ref r) {
    Ins *d = def(r);
    return d && d->op == Alloc;
  }
  bool apart(Ref a, Ref b) {   // two roots whose memory differs
    if (a == b) return false;
    if (a < 0 && b < 0) return false;   // (one may be an alias of the other, here or in another file)
    bool x = local(a), y = local(b);
    if (x && y) return true;
    return (x && (b < 0 || !escaped[a])) || (y && (a < 0 || !escaped[b]));
  }
  void clobber(Ref at, int64_t size) {
    Ref root = 0;
    int64_t off = 0;
    if (!where(at, &root, &off)) {
      now.clear();
      jnow.clear();
      pnow.clear();
      return;
    }
    pnow.erase(std::remove_if(pnow.begin(), pnow.end(), [&](const PartHeld &h) {
      if (h.root == root) return h.off < off + size && off < h.off + h.size;
      return !apart(h.root, root);
    }), pnow.end());
    now.erase(std::remove_if(now.begin(), now.end(), [&](const Held &h) {
      if (h.root == root) return h.off < off + size && off < h.off + h.size;
      return !apart(h.root, root);
    }), now.end());
    jnow.erase(std::remove_if(jnow.begin(), jnow.end(), [&](const JoinHeld &h) {
      if (h.root == root) return h.off < off + size && off < h.off + h.size;
      return !apart(h.root, root);
    }), jnow.end());
  }
  void barrier() {   // what others may write
    now.erase(std::remove_if(now.begin(), now.end(), [&](const Held &h) { return !local(h.root) || escaped[h.root]; }), now.end());
    jnow.erase(std::remove_if(jnow.begin(), jnow.end(), [&](const JoinHeld &h) { return !local(h.root) || escaped[h.root]; }), jnow.end());
    pnow.erase(std::remove_if(pnow.begin(), pnow.end(), [&](const PartHeld &h) { return !local(h.root) || escaped[h.root]; }), pnow.end());
  }
  void hold(Ref at, uint8_t size, uint8_t cls, Ref val, bool store) {
    Held h{0, 0, val, size, cls, store};
    if (!val || !where(at, &h.root, &h.off)) return;
    if (now.size() >= 48) now.erase(now.begin());
    now.push_back(h);
  }
  // The load I becomes its value (which is returned), or an operation on it (I is then that), or stays (0).
  Ref forward(Ins &i, int32_t bi) {
    Ref root = 0;
    int64_t off = 0;
    if (!where(i.a, &root, &off)) return 0;
    for (size_t k = now.size(); k-- > 0;) {
      const Held &h = now[k];
      if (h.root != root || h.off != off || h.size != i.size) continue;
      if (isfp(h.cls) != isfp(i.cls)) {
        if (i.size < 4 || (i.size == 4 && i.cls == L)) return 0;
        i.op = Cast;
        i.acls = h.cls;
      } else if (i.size == 8 || isfp(i.cls)) {
        if (h.val < 0) return find(h.val, i.cls);
        return f.tmp[h.val].cls == i.cls ? h.val : 0;
      } else if (i.size == 4 && i.cls == W) {
        return h.val < 0 ? f.isnum(h.val) ? f.number((int32_t)f.num(h.val)) : P == W ? h.val : 0 : f.tmp[h.val].cls == W ? h.val : 0;
      } else {
        i.op = Ext;
        i.acls = W;
      }
      i.a = h.val;
      i.b = 0;
      return 0;
    }
    /* Diamond store-to-load forwarding: materialize a Phi when both predecessors stored
     * to the same (root, off, size, cls) with different values. */
    for (size_t k = jnow.size(); k-- > 0;) {
      const JoinHeld &jh = jnow[k];
      if (jh.root != root || jh.off != off || jh.size != i.size || jh.cls != i.cls) continue;
      if (!(i.size == 8 || isfp(i.cls) || (i.size == 4 && i.cls == W))) continue;
      auto fit = [&](Ref v) -> Ref {
        if (v < 0) {
          if (i.size == 4 && i.cls == W) return f.isnum(v) ? f.number((int32_t)f.num(v)) : P == W ? v : 0;
          return find(v, i.cls);
        }
        return f.tmp[v].cls == i.cls ? v : 0;
      };
      Ref a0 = fit(jh.v0), a1 = fit(jh.v1);
      if (!a0 || !a1) continue;
      Blk &b = f.blk[bi];
      Ref nt = 0;
      for (const Phi &ep : b.phi)
        if (ep.cls == i.cls && ep.blk.size() == 2 &&
            ((ep.blk[0] == b.pred[0] && ep.blk[1] == b.pred[1] && ep.arg[0] == a0 && ep.arg[1] == a1) ||
             (ep.blk[0] == b.pred[1] && ep.blk[1] == b.pred[0] && ep.arg[0] == a1 && ep.arg[1] == a0))) {
          nt = ep.to;
          break;
        }
      if (!nt) {
        nt = f.newtmp(i.cls);
        if (rep.size() < f.tmp.size()) rep.resize(f.tmp.size(), 0);
        Phi p;
        p.to = nt;
        p.cls = i.cls;
        p.blk = {b.pred[0], b.pred[1]};
        p.arg = {a0, a1};
        b.phi.push_back(std::move(p));
        f.tmp[nt].blk = bi;
      }
      now.push_back({jh.off, jh.root, nt, jh.size, jh.cls, false});
      jnow.erase(jnow.begin() + k);
      changed = true;
      return nt;
    }
    /* A place that only some predecessors know: the others read it at their ends, where this load would have read it (each of them
     * goes nowhere else, and nothing wrote between the block's start and this load), and the load is the phi of them all. */
    for (size_t k = pnow.size(); k-- > 0;) {
      const PartHeld &ph = pnow[k];
      if (ph.root != root || ph.off != off || ph.size != i.size || ph.cls != i.cls) continue;
      if (!(i.size == 8 || isfp(i.cls) || (i.size == 4 && i.cls == W))) continue;
      Blk &b = f.blk[ph.home];
      if (ph.v.size() != b.pred.size()) continue;
      const Ref addr = find(i.a);
      Ref was = 0;
      for (const Made &md : made)
        if (md.home == ph.home && md.root == root && md.off == off && md.size == i.size && md.cls == i.cls) was = md.to;
      if (was) {
        now.push_back({ph.off, ph.root, was, ph.size, ph.cls, false});
        pnow.erase(pnow.begin() + k);
        changed = true;
        return was;
      }
      std::vector<Ref> args;
      bool ok = true;
      for (size_t q = 0; q < b.pred.size() && ok; q++) {
        Ref v = ph.v[q];
        if (v < 0) {
          if (i.size == 4 && i.cls == W) v = f.isnum(v) ? f.number((int32_t)f.num(v)) : P == W ? v : 0;
          else v = find(v, i.cls);
        } else if (v > 0 && f.tmp[v].cls != i.cls) v = 0;
        if (!v) {
          const Blk &pb = f.blk[b.pred[q]];
          ok = pb.jt == Jjmp && pb.s1 == ph.home && pb.pad < 0 && (addr < 0 || dominates(addr, b.pred[q]));
        }
        args.push_back(v);
      }
      if (!ok) continue;
      for (size_t q = 0; q < b.pred.size(); q++) {
        if (args[q]) continue;
        Blk &pb = f.blk[b.pred[q]];
        Ins l = i;
        l.a = addr;
        l.to = f.newtmp(i.cls);
        f.tmp[l.to].blk = b.pred[q];
        f.tmp[l.to].ins = (int32_t)pb.ins.size();
        pb.ins.push_back(l);
        held[b.pred[q]].push_back({ph.off, ph.root, l.to, ph.size, ph.cls, false});
        args[q] = l.to;
      }
      const Ref nt = f.newtmp(i.cls);
      if (rep.size() < f.tmp.size()) rep.resize(f.tmp.size(), 0);
      Phi np;
      np.to = nt;
      np.cls = i.cls;
      np.blk = b.pred;
      np.arg = args;
      b.phi.push_back(std::move(np));
      f.tmp[nt].blk = ph.home;
      made.push_back({ph.home, ph.off, ph.root, nt, ph.size, ph.cls});
      now.push_back({ph.off, ph.root, nt, ph.size, ph.cls, false});
      pnow.erase(pnow.begin() + k);
      changed = true;
      return nt;
    }
    if (!isfp(i.cls)) part(i, root, off);
    return 0;
  }
  int shift = 0;        // by how much the operand of what `part` made of a load has to be shifted to the right before it
  uint8_t across = W;   // and as what: the class of the store, as a w value may be stored as a long (its extuw was dropped)
  int64_t moved = 0;    // the instructions that made room for such shifts
  // SIZE bytes at AT in the value of H, when it was loaded from (or is stored at) another place too where just those are known: the copy of
  // a structure one of whose fields was stored last. The field's value is then all that is used, and not the read of the whole, which
  // would have to wait for the stores before it: a processor does not put a value together from two of them.
  Ref piece(const Held &h, int64_t at, uint8_t size) {
    for (const Held &g : now) {
      if (g.val != h.val || g.val < 0 || isfp(g.cls) || g.size < at + size || (g.root == h.root && g.off == h.off)) continue;
      for (const Held &e : now)
        if (e.root == g.root && e.off == g.off + at && e.size == size && !isfp(e.cls)) return e.val;
    }
    return 0;
  }
  // The load I of a part of a wider value that is known becomes the extension of those bits. Not of the upper ones of a value that was
  // loaded: reading them from the memory as well takes fewer instructions. (All of the targets have the low byte first.)
  void part(Ins &i, Ref root, int64_t off) {
    for (size_t k = now.size(); k-- > 0;) {
      const Held &h = now[k];
      if (h.root != root || h.size <= i.size || off < h.off || off + i.size > h.off + h.size) continue;
      if (isfp(h.cls)) return;
      const int by = (int)(off - h.off) * 8;
      if (Ref r = piece(h, off - h.off, i.size)) i.a = r;
      else if (h.val < 0) {
        if (!f.isnum(h.val)) return;
        i.a = f.number((int64_t)((uint64_t)f.num(h.val) >> by));
      } else {
        if (isfp(f.tmp[h.val].cls) || (by && (!h.store || moved > 1 << 20))) return;
        i.a = h.val;
        shift = by;
        across = h.size == 8 ? L : W;
      }
      i.op = Ext;
      i.acls = W;
      i.sign = i.sign && !(i.size == 4 && i.cls == W);   // (that is the low half as it is)
      i.b = 0;
      return;
    }
  }
  // Before instruction K of block B, whose operand is that of the shift.
  void shifted(int32_t bi, size_t k) {
    std::vector<Ins> &v = f.blk[bi].ins;
    Ins s;
    s.op = Shr;
    s.a = v[k].a;
    s.b = f.number(shift);
    s.cls = s.acls = across;
    s.to = v[k].a = f.newtmp(s.cls);
    s.loc = v[k].loc;
    f.tmp[s.to].blk = bi;
    v.insert(v.begin() + k, s);
    for (size_t n = k; n < v.size(); n++)
      if (v[n].to > 0 && v[n].op != Nop) f.tmp[v[n].to].ins = (int32_t)n;
    moved += (int64_t)(v.size() - k);
    rep.resize(f.tmp.size(), 0);
    shift = 0;
  }
  void enter(int32_t bi) {   // what all predecessors leave
    now.clear();
    jnow.clear();
    pnow.clear();
    const Blk &b = f.blk[bi];
    if (b.pad >= 0 || b.pred.empty()) return;
    bool any = false;
    body.clear();
    for (int32_t p : b.pred) {
      if (f.blk[p].rpo < 0) return now.clear();
      if (f.blk[p].rpo >= b.rpo) {   // from the end of a loop
        if (!inside(bi, p)) return now.clear();
        body.push_back(p);
        continue;
      }
      const std::vector<Held> &o = held[p];
      if (any) now.erase(std::remove_if(now.begin(), now.end(), [&](const Held &h) { return std::find(o.begin(), o.end(), h) == o.end(); }), now.end());
      else now = o;
      any = true;
    }
    if (!body.empty()) return around(bi);
    if (b.pred.size() == 2) {
      const std::vector<Held> &h0 = held[b.pred[0]], &h1 = held[b.pred[1]];
      for (const Held &x : h0) {
        if (std::find(now.begin(), now.end(), x) != now.end()) continue;
        for (const Held &y : h1)
          if (y.root == x.root && y.off == x.off && y.size == x.size && y.cls == x.cls && y.val != x.val) {
            jnow.push_back({x.off, x.root, x.val, y.val, x.size, x.cls});
            break;
          }
      }
    }
    if (!partial) return;
    if (b.pred.size() == 1) {   // (what its one predecessor still waits for)
      pnow = pheld[b.pred[0]];
      return;
    }
    if (b.pred.size() < 2 || b.pred.size() > 4) return;
    for (size_t q = 0; q < b.pred.size(); q++)
      for (size_t r = q + 1; r < b.pred.size(); r++)
        if (b.pred[q] == b.pred[r]) return;
    auto at = [](const Held &h, const Held &x) { return h.root == x.root && h.off == x.off && h.size == x.size && h.cls == x.cls; };
    for (int32_t p : b.pred)
      for (const Held &x : held[p]) {
        if (pnow.size() >= 32) return;
        if (!local(x.root) || isfp(x.cls)) continue;   // (the frames of calls: what a call may have written)
        if (std::any_of(now.begin(), now.end(), [&](const Held &h) { return h.root == x.root && h.off == x.off && h.size == x.size; })) continue;
        if (std::any_of(jnow.begin(), jnow.end(), [&](const JoinHeld &h) { return h.root == x.root && h.off == x.off && h.size == x.size; })) continue;
        if (std::any_of(pnow.begin(), pnow.end(), [&](const PartHeld &h) { return h.root == x.root && h.off == x.off && h.size == x.size; })) continue;
        PartHeld e{x.off, x.root, x.size, x.cls, {}, bi};
        for (int32_t o : b.pred) {
          Ref v = 0;
          const std::vector<Held> &ho = held[o];
          for (size_t k = ho.size(); k-- > 0 && !v;)
            if (at(ho[k], x)) v = ho[k].val;
          e.v.push_back(v);
        }
        pnow.push_back(std::move(e));
      }
  }
  bool partial = false;   // (`pnow` is kept: the caller's choice)
  // Into a loop goes what is known before it and nothing in it may write. (A loop that waits for another thread reads its memory with
  // vload or a call, and nothing is known behind those.) The blocks of the loop: from its ends back to the header.
  std::vector<int32_t> body, seen;
  bool inside(int32_t h, int32_t b) const { return f.blk[h].dpre <= f.blk[b].dpre && f.blk[b].dpre < f.blk[h].dpost; }
  void around(int32_t h) {
    seen.resize(f.blk.size(), -1);
    seen[h] = h;
    for (int32_t p : body) seen[p] = h;
    if (std::find(body.begin(), body.end(), h) == body.end()) body.push_back(h);
    for (size_t k = 0; k < body.size() && !now.empty(); k++) {
      const Blk &b = f.blk[body[k]];
      if (b.pad >= 0) return now.clear();
      for (const Ins &i : b.ins) changes(i);
      if (body[k] == h) continue;
      for (int32_t p : b.pred)
        if (seen[p] != h) seen[p] = h, body.push_back(p);
    }
  }
  void changes(const Ins &i) {
    switch (i.op) {
      case Store: return clobber(i.b, i.size);
      case Maskstore: return clobber(i.b, 32);
      case Blit: return clobber(i.b, i.aux);
      case Xadd: case Cmpxchg0: case Cmpxchg1:
        barrier();
        return clobber(i.op == Cmpxchg1 ? 0 : i.a, 8);
      case Call: case Vastart: case Vload: return barrier();
    }
  }
  // Whether N bytes at R were stored in parts of 8 bytes or less, by what is known: a copy that reads 16 of them at once would have to wait
  // until both stores are in the cache, and they wait for each instruction before them. (A store of 16 where the copy reads 16 is
  // no such part: a vector that is passed by value is stored whole, and its callee reads it whole.)
  bool parts(Ref r, int64_t n) {
    Ref root = 0;
    int64_t off = 0;
    return n >= 16 && n <= 64 && where(r, &root, &off) &&
           std::any_of(now.begin(), now.end(), [&](const Held &h) {
             return h.store && h.root == root && h.off >= off && h.off + h.size <= off + n && (h.size < 16 || (h.off - off) % 16);
           });
  }
  void copied(Ins &i) {   // what is known of its source is of the copy too
    i.sign = parts(i.a, i.aux);
    std::vector<Held> of;
    Held to{};
    Ref root = 0;
    int64_t off = 0;
    if (where(i.a, &root, &off) && where(i.b, &to.root, &to.off))
      for (const Held &h : now)
        if (h.root == root && h.off >= off && h.off + h.size <= off + i.aux) of.push_back(h);
    clobber(i.b, i.aux);
    for (Held &h : of) {
      h.root = to.root;
      h.off += to.off - off;
      h.store = i.sign;
      if (now.size() >= 48) now.erase(now.begin());
      now.push_back(h);
    }
  }
  void memory(Ins &i) {   // the effect of I, whose operands are the new ones
    switch (i.op) {
      case Store:
        changes(i);
        if (i.sign) return;   // (a marker: nothing may count on its value, as Opt::delay may drop it)
        return hold(i.b, i.size, i.cls, i.a, true);
      case Load: return hold(i.a, i.size, i.cls, i.to, false);
      case Blit: return copied(i);
      default: return changes(i);
    }
  }
  void locals() {
    size_t n = f.tmp.size();
    std::vector<Ref> root(n, 0);
    escaped.assign(n, 0);
    isread.assign(n, 0);
    auto esc = [&](Ref r) {
      if (r > 0 && root[r]) escaped[root[r]] = 1;
    };
    auto rd = [&](Ref r) {
      if (r > 0 && root[r]) isread[root[r]] = 1;
    };
    for (int32_t bi : f.order)
      for (Ins &i : f.blk[bi].ins) {
        switch (i.op) {
          case Nop: continue;
          case Alloc: root[i.to] = i.to; esc(i.a); continue;
          case Copy: if (i.a > 0) root[i.to] = root[i.a]; continue;
          case Add:
            if (f.isnum(i.b) && i.a > 0) root[i.to] = root[i.a];
            else esc(i.a), esc(i.b);
            continue;
          case Load: rd(i.a); continue;
          case Store: esc(i.a); continue;
          case Blit: rd(i.a); continue;
          case Call: {
            const CallInfo &c = f.calls[i.aux];
            for (const Arg &a : c.args) a.type >= 0 ? rd(a.r) : esc(a.r);
            esc(c.env);
          }
        }
        esc(i.a);
        esc(i.b);
      }
    for (int32_t bi : f.order) {
      const Blk &b = f.blk[bi];
      esc(b.jarg);
      for (const Phi &p : b.phi)
        for (Ref r : p.arg) esc(r);
    }
  }
  // Stores to memory that nothing reads.
  void unread() {
    locals();
    for (int32_t bi : f.order)
      for (Ins &i : f.blk[bi].ins) {
        Ref root = 0;
        int64_t off;
        if ((i.op == Store || i.op == Blit) && where(i.b, &root, &off) && root > 0 && local(root) && !escaped[root] && !isread[root]) i.op = Nop;
      }
  }

  // Stores that a later store writes over on every way on, with no read of that memory between them (a register of the frame
  // that takes each step of a chain in turn). After gvn, whose locals() this reads.
  void overwritten() {
    struct Late {
      Ref root;
      int64_t off, size;
    };
    std::vector<Late> late;
    std::vector<std::vector<Late>> first(f.blk.size());   // what holds at the start of each block
    std::vector<char> done(f.blk.size(), 0);
    for (size_t n = f.order.size(); n-- > 0;) {
      const int32_t bi = f.order[n];
      Blk &b = f.blk[bi];
      // at its end: what every block behind it starts with (one that was not walked yet, along a back edge, starts with nothing)
      late.clear();
      bool one = true;
      b.succs([&](int32_t t) {
        if (!done[t]) return late.clear(), void(one = false);
        if (one) return late = first[t], void(one = false);
        late.erase(std::remove_if(late.begin(), late.end(), [&](const Late &l) {
          for (const Late &o : first[t])
            if (o.root == l.root && o.off == l.off && o.size == l.size) return false;
          return true;
        }), late.end());
      });
      for (size_t k = b.ins.size(); k-- > 0;) {
        Ins &i = b.ins[k];
        Ref root = 0;
        int64_t off = 0;
        if (i.op == Nop) continue;
        if (i.op == Store) {
          if (!where(i.b, &root, &off)) continue;   // (somewhere: it reads nothing)
          bool covered = false;
          for (const Late &l : late) covered = covered || (l.root == root && l.off <= off && off + i.size <= l.off + l.size);
          if (covered) i.op = Nop, changed = true;
          else if (late.size() < 32 && !i.sign) late.push_back({root, off, i.size});   // (a marker may be dropped: Opt::delay)
        } else if (i.op == Load) {
          if (!where(i.a, &root, &off)) late.clear();
          else
            late.erase(std::remove_if(late.begin(), late.end(), [&](const Late &l) {
              return l.root == root ? l.off < off + i.size && off < l.off + l.size : !apart(l.root, root);
            }), late.end());
        } else if (!pure(i.op) && i.op != Alloc) {
          late.clear();
        }
      }
      first[bi] = late;
      done[bi] = 1;
    }
  }
  // Stores to memory of the function's own (Fn::own: an alloc that nothing but addresses made from it here reads or writes
  // between two calls) wait until something may read them: a call, a load that may be of them, the end of a loop's turn.
  // One whose memory is dead first (a `dead` marker, a store over all of it, the function's return) is never made. So a
  // store that only a rarely run block's call reads is made there and not on the way that is taken: the registers of a
  // frame that a slow way's call reads. A store waits only when every place it would then be made at is cold, or right
  // before a call of another block. Where the ways to a block left different values waiting (or one, a cold one, left
  // none), the value is a phi (with a read at the end of the cold way), and a read of all of a waiting store is its value.
  // A marker is a store of the value the IL gives that no pass counts on (it hides no earlier store and gives no later
  // load its value): it is dropped here in any case, and what waits for its place with it, but that only where the memory
  // holds a value that was stored (see HELD below).
  // Returns whether blocks were added.
  bool delay() {
    const size_t nb = f.blk.size();
    auto strip = [&]() {   // (no pass before this one counted on what a marker stores)
      for (int32_t bi : f.order)
        for (Ins &i : f.blk[bi].ins)
          if (i.op == Store && i.sign) i.op = Nop, i.sign = false, changed = true;
    };
    std::vector<char> isown(f.tmp.size(), 0);
    bool any = false;
    for (Ref r : f.own)
      if (Ins *d = def(r); d && d->op == Alloc) isown[r] = 1, any = true;
    if (!any || f.ehtab) return strip(), false;
    // what an address is made from: 0 nothing of the function's own, an own alloc, or Many (also what a call gave).
    // A value that is read from another alloc of the function is what was stored there (SLOT: the IL of mrbbc keeps
    // each temporary in one, and not every read of it becomes its value), or Many when others may write the alloc.
    const Ref Many = -1;
    locals();
    std::vector<Ref> der(f.tmp.size(), 0), slot(f.tmp.size(), 0);
    // (where() of each temporary, once: 0 not asked yet, 1 known, 2 not known)
    std::vector<char> wknown(f.tmp.size(), 0);
    std::vector<Ref> wroot(f.tmp.size(), 0);
    std::vector<int64_t> woff(f.tmp.size(), 0);
    auto at = [&](Ref r, Ref *root, int64_t *off) {
      if (r <= 0 || r >= (Ref)wknown.size()) return where(r, root, off);
      if (!wknown[r]) wknown[r] = where(r, &wroot[r], &woff[r]) ? 1 : 2;
      *root = wroot[r], *off = woff[r];
      return wknown[r] == 1;
    };
    auto of = [&](Ref r) -> Ref {
      r = find(r);
      return r > 0 ? der[r] : 0;
    };
    auto join = [&](Ref a, Ref b) -> Ref { return a == 0 ? b : b == 0 || a == b ? a : Many; };
    for (bool more = true; more;) {
      more = false;
      for (int32_t bi : f.order) {
        const Blk &b = f.blk[bi];
        for (const Phi &p : b.phi) {
          Ref d = der[p.to];
          for (Ref a : p.arg) d = join(d, of(a));
          if (d != der[p.to]) der[p.to] = d, more = true;
        }
        for (const Ins &i : b.ins) {
          if (i.op == Store || i.op == Blit) {
            Ref root = 0;
            int64_t off = 0;
            if (at(i.b, &root, &off) && root > 0 && local(root) && !isown[root]) {
              const Ref d = i.op == Blit ? Many : join(slot[root], of(i.a));
              if (d != slot[root]) slot[root] = d, more = true;
            }
          }
          if (i.op == Nop || i.to <= 0) continue;
          Ref d = der[i.to];
          switch (i.op) {
            case Alloc: d = isown[i.to] ? i.to : 0; break;
            case Cmp: break;
            case Load: case Vload: {   // (what other memory holds is not the function's own: the promise)
              Ref root = 0;
              int64_t off = 0;
              if (!at(i.a, &root, &off)) break;
              if (root > 0 && local(root) && !isown[root]) d = escaped[root] ? Many : join(d, slot[root]);
              break;
            }
            case Call: case Callhi: case Ehptr: case Ehsel: case Tlv: case Xadd: case Cmpxchg0: case Cmpxchg1: case Maskload: case Vec:
              d = Many;
              break;
            case Select: d = join(d, join(join(of(i.a), of(i.b)), of((Ref)i.aux))); break;
            default: d = join(d, join(of(i.a), of(i.b))); break;
          }
          if (d != der[i.to]) der[i.to] = d, more = true;
        }
      }
    }
    // the places: what the stores of known offsets into own allocs write
    struct Place {
      Ref root;
      int64_t off, size;
    };
    std::vector<Place> places;
    auto place_of = [&](Ref root, int64_t off, int64_t size) {
      for (size_t k = 0; k < places.size(); k++)
        if (places[k].root == root && places[k].off == off && places[k].size == size) return (int)k;
      places.push_back({root, off, size});
      return (int)places.size() - 1;
    };
    // an access: 0 not of own memory, 1 a known place (root, off), 2 somewhere in root, 3 anywhere
    auto access = [&](Ref p, Ref *root, int64_t *off) {
      if (at(p, root, off)) {
        if (*root > 0 && *root < (Ref)isown.size() && isown[*root]) return 1;
        if (*root < 0) return 0;
        Ref d = *root < (Ref)der.size() ? der[*root] : Many;
        if (d == 0) return 0;
        if (d == Many) return 3;
        *root = d;
        return 2;
      }
      return 3;
    };
    for (int32_t bi : f.order)
      for (const Ins &i : f.blk[bi].ins) {
        Ref root = 0;
        int64_t off = 0;
        if (i.op == Store && access(i.b, &root, &off) == 1) place_of(root, off, i.size);
      }
    if (places.empty() || places.size() > 4096) return strip(), false;
    const size_t np = places.size(), nw = (np + 63) / 64;
    // the instructions that count, of each block: an access that may be of own memory, and what is not pure
    std::vector<std::vector<int32_t>> evs(nb);
    for (int32_t bi : f.order) {
      const std::vector<Ins> &v = f.blk[bi].ins;
      for (size_t k = 0; k < v.size(); k++) {
        const Ins &i = v[k];
        Ref root = 0;
        int64_t off = 0;
        if (i.op == Nop) continue;
        if (i.op == Store ? access(i.b, &root, &off) != 0 : i.op == Load ? access(i.a, &root, &off) != 0 : !pure(i.op)) evs[bi].push_back((int32_t)k);
      }
    }
    typedef std::vector<uint64_t> Bits;
    auto bit = [](const Bits &s, size_t k) { return (s[k / 64] >> (k % 64) & 1) != 0; };
    // the places an access may be of (all: every byte of the place is in it)
    auto touched = [&](int kind, Ref root, int64_t off, int64_t size, bool all, Bits &out) {
      for (size_t k = 0; k < np; k++) {
        const Place &p = places[k];
        bool hit = kind == 3 || (p.root == root && (kind == 2 || (all ? off <= p.off && p.off + p.size <= off + size
                                                                     : p.off < off + size && off < p.off + p.size)));
        if (hit) out[k / 64] |= 1ull << (k % 64);
      }
    };
    // what an instruction does to the liveness behind it: the places it reads, and those it writes all of
    auto effect = [&](const Ins &i, Bits &reads, Bits &kills) {
      Ref root = 0;
      int64_t off = 0;
      switch (i.op) {
        case Store:
          if (access(i.b, &root, &off) == 1) touched(1, root, off, i.size, true, kills);
          return;
        case Load: {
          int k = access(i.a, &root, &off);
          if (k) touched(k, root, off, i.size, false, reads);
          return;
        }
        default:
          if (!pure(i.op) && i.op != Nop) touched(3, 0, 0, 0, false, reads);
      }
    };
    /* A marker is dropped only where the memory of its place holds a value that was stored there (HELD): what reads all of
     * the memory then (a call, whose collector looks at the whole frame) finds a value the place had, though not its last
     * one. A place is held from the first such instruction on that comes after a store to it (SET; a marker's own is none): the pass makes that
     * store before the instruction at the latest. So is it from the first store on each way on, which stays where it is
     * when its place has markers (PINNED: the fill of the frame). The other markers are taken out here. */
    std::vector<std::pair<int32_t, int32_t>> pinned;
    {
      Bits marked(nw, 0);   // the places with a marker that does not count without a pin (the first turn finds them)
      for (int turn = 0; turn < 2; turn++) {
      std::vector<Bits> held(nb, Bits(nw, ~0ull)), set(nb, Bits(nw, ~0ull));
      std::vector<char> seen(nb, 0);
      // (returns whether the instruction is a store that is pinned)
      auto step = [&](const Ins &i, Bits &h, Bits &st, Bits &tmp) {
        Ref root = 0;
        int64_t off = 0;
        bool pin = false;
        if (i.op == Store) {
          if (access(i.b, &root, &off) != 1) return false;
          const size_t pl = (size_t)place_of(root, off, i.size);
          if (i.sign) return false;
          if (bit(marked, pl) && !bit(st, pl)) h[pl / 64] |= 1ull << (pl % 64), pin = true;
          std::fill(tmp.begin(), tmp.end(), 0);
          touched(1, root, off, i.size, true, tmp);
          for (size_t w = 0; w < nw; w++) st[w] |= tmp[w];
        } else if (i.op != Nop && i.op != Load && !pure(i.op)) {
          for (size_t w = 0; w < nw; w++) h[w] |= st[w];
        }
        return pin;
      };
      auto start = [&](int32_t bi, Bits &h, Bits &st) {
        const Blk &b = f.blk[bi];
        const bool top = bi == 0 || b.pad >= 0 || b.pred.empty();
        std::fill(h.begin(), h.end(), top ? 0 : ~0ull);
        std::fill(st.begin(), st.end(), top ? 0 : ~0ull);
        if (top) return;
        for (int32_t p : b.pred) {
          if (!seen[p]) continue;
          for (size_t w = 0; w < nw; w++) h[w] &= held[p][w], st[w] &= set[p][w];
        }
      };
      Bits h(nw), st(nw), tmp(nw);
      // what is set first (the pins hang on it), then what is held
      for (int phase = 0; phase < 2; phase++)
        for (bool more = true; more;) {
          more = false;
          for (int32_t bi : f.order) {
            start(bi, h, st);
            for (int32_t k : evs[bi]) step(f.blk[bi].ins[k], h, st, tmp);
            if (phase == 0) std::fill(h.begin(), h.end(), ~0ull);
            if (!seen[bi] || h != held[bi] || st != set[bi]) held[bi] = h, set[bi] = st, seen[bi] = 1, more = true;
          }
        }
      for (int32_t bi : f.order) {
        start(bi, h, st);
        for (int32_t k : evs[bi]) {
          Ins &i = f.blk[bi].ins[k];
          Ref root = 0;
          int64_t off = 0;
          if (i.op == Store && i.sign && !(access(i.b, &root, &off) == 1 && bit(h, (size_t)place_of(root, off, i.size)))) {
            if (turn == 0 && access(i.b, &root, &off) == 1) {
              const size_t pl = (size_t)place_of(root, off, i.size);
              marked[pl / 64] |= 1ull << (pl % 64);
            } else {
              i.op = Nop, i.sign = false, changed = true;
            }
          }
          if (step(i, h, st, tmp) && turn == 1) pinned.push_back({bi, k});
        }
      }
      }
    }
    std::vector<Bits> livein(nb, Bits(nw, 0));
    auto liveout = [&](const Blk &b, Bits &s) {
      std::fill(s.begin(), s.end(), 0);
      b.succs([&](int32_t t) {
        for (size_t w = 0; w < nw; w++) s[w] |= livein[t][w];
      });
    };
    for (bool more = true; more;) {
      more = false;
      for (size_t n = f.order.size(); n-- > 0;) {
        const int32_t bi = f.order[n];
        const Blk &b = f.blk[bi];
        Bits s(nw), reads(nw), kills(nw);
        liveout(b, s);
        for (size_t e = evs[bi].size(); e-- > 0;) {
          std::fill(reads.begin(), reads.end(), 0);
          std::fill(kills.begin(), kills.end(), 0);
          effect(b.ins[evs[bi][e]], reads, kills);
          for (size_t w = 0; w < nw; w++) s[w] = (s[w] & ~kills[w]) | reads[w];
        }
        if (s != livein[bi]) livein[bi] = s, more = true;
      }
    }
    // the walk forward: what waits at the end of each block
    struct Wait {
      int place;
      int rec;       // >= 0: its value is the phi of a join (recs), else ins.a
      Ins ins;
      std::vector<std::pair<int32_t, int32_t>> from;   // the stores it is
    };
    // The value of a place where ways meet that do not agree on it: a phi of what waits on each, and of a read at the end of
    // a way where nothing waits (a cold one that goes nowhere else: the memory holds the value there).
    struct Rec {
      int32_t blk;
      int place;
      std::vector<Ref> val;    // by predecessor: the value, or 0 with
      std::vector<int> sub;    // the rec that is the value, or -1: a read at the predecessor's end
      Ref to = 0;
      bool used = false;
    };
    struct Made {
      int32_t blk, before;   // before an instruction of blk (its size: at its end), or
      int32_t from, to;      // on the edge from -> to (blk < 0)
      int place, rec;
      Ins ins;
    };
    struct Fwd {
      int32_t blk, at;
      int rec;
      Ref val;
    };
    // the liveness behind each instruction that counts (BEHIND: nw words each, a block's from FIRST on)
    std::vector<size_t> first(nb, 0);
    size_t total = 0;
    for (int32_t bi : f.order) first[bi] = total, total += f.blk[bi].ins.size();
    std::vector<uint64_t> behind(total * nw);
    {
      Bits s(nw), reads(nw), kills(nw);
      for (int32_t bi : f.order) {
        const Blk &b = f.blk[bi];
        liveout(b, s);
        for (size_t e = evs[bi].size(); e-- > 0;) {
          const size_t k = (size_t)evs[bi][e];
          std::copy(s.begin(), s.end(), behind.begin() + (long)((first[bi] + k) * nw));
          std::fill(reads.begin(), reads.end(), 0);
          std::fill(kills.begin(), kills.end(), 0);
          effect(b.ins[k], reads, kills);
          for (size_t w = 0; w < nw; w++) s[w] = (s[w] & ~kills[w]) | reads[w];
        }
      }
    }
    std::vector<std::vector<char>> stay(nb);   // the stores that are made where they are
    for (int32_t bi : f.order) stay[bi].assign(f.blk[bi].ins.size(), 0);
    for (auto [bi, k] : pinned) stay[bi][k] = 1;
    std::vector<std::vector<Wait>> out(nb), in(nb);
    std::vector<Rec> recs;
    std::vector<Made> made;
    std::vector<Fwd> fwd;
    std::vector<std::pair<int32_t, int32_t>> gone;   // the stores that leave their place
    auto same = [](const Wait &x, const Wait &y) {
      return x.place == y.place && x.rec == y.rec && (x.rec >= 0 || (x.ins.a == y.ins.a && x.ins.b == y.ins.b)) && x.ins.cls == y.ins.cls;
    };
    auto single = [&](const Blk &b) { return b.jt == Jjmp && b.eh < 0; };
    auto word = [&](const Wait &w) {   // a value a phi of longs may take
      if (w.ins.size != 8 || w.ins.cls != L) return false;
      return w.rec >= 0 || w.ins.a < 0 || f.tmp[w.ins.a].cls == L;
    };
    for (int round = 0;; round++) {
      bool again = false;
      made.clear();
      gone.clear();
      fwd.clear();
      recs.clear();
      auto hot = [&](const Wait &w) {   // made where the code is not cold: its stores stay where they are
        for (auto [sb, sk] : w.from)
          if (!stay[sb][sk]) stay[sb][sk] = 1, again = true;
      };
      std::vector<char> done(nb, 0);
      for (int32_t bi : f.order) {
        Blk &b = f.blk[bi];
        std::vector<Wait> cur;
        bool all = bi != 0 && b.pad < 0 && !b.pred.empty();
        for (int32_t p : b.pred) all = all && done[p];
        for (size_t q = 0; q < b.pred.size(); q++)
          for (size_t r = q + 1; r < b.pred.size(); r++) all = all && b.pred[q] != b.pred[r];
        if (all) {
          Bits seen(nw);
          for (int32_t p0 : b.pred)
            for (const Wait &w0 : out[p0]) {
              const size_t pl = (size_t)w0.place;
              if (bit(seen, pl)) continue;
              seen[pl / 64] |= 1ull << (pl % 64);
              if (!bit(livein[bi], pl)) continue;
              std::vector<const Wait *> at;
              bool agree = true, phi = b.pred.size() > 1;
              for (int32_t p : b.pred) {
                const Wait *w = nullptr;
                for (const Wait &o : out[p])
                  if (o.place == w0.place) w = &o;
                at.push_back(w);
                agree = agree && w && same(*w, w0);
                phi = phi && (w ? word(*w) : f.blk[p].cold && single(f.blk[p]) && f.blk[p].pad < 0);
              }
              Wait n = w0;
              if (!agree) {
                if (!phi) continue;
                Rec r;
                r.blk = bi;
                r.place = w0.place;
                for (const Wait *w : at) {
                  r.val.push_back(w && w->rec < 0 ? w->ins.a : 0);
                  r.sub.push_back(w ? w->rec : -1);
                }
                n.rec = (int)recs.size();
                n.ins.a = 0;
                recs.push_back(std::move(r));
              }
              n.from.clear();
              for (const Wait *w : at)
                if (w)
                  for (auto o : w->from)
                    if (std::find(n.from.begin(), n.from.end(), o) == n.from.end()) n.from.push_back(o);
              cur.push_back(std::move(n));
            }
        }
        in[bi] = cur;
        const uint64_t *after = &behind[first[bi] * nw];   // (of instruction k: after + k * nw)
        auto live = [&](size_t k, size_t pl) { return (after[k * nw + pl / 64] >> (pl % 64) & 1) != 0; };
        auto make = [&](Bits &which, int32_t k) {   // the waiting stores of the places WHICH are made before instruction k
          for (size_t n = 0; n < cur.size();) {
            if (!bit(which, (size_t)cur[n].place)) {
              n++;
              continue;
            }
            // (before a call of another block is as good as cold: the way with the call pays, and the store is made no more often)
            if (!b.cold && !(b.ins[k].op == Call && cur[n].from[0].first != bi)) hot(cur[n]);
            made.push_back({bi, k, -1, -1, cur[n].place, cur[n].rec, cur[n].ins});
            cur.erase(cur.begin() + (long)n);
          }
        };
        Bits reads(nw), kills(nw);
        for (int32_t ek : evs[bi]) {
          const size_t k = (size_t)ek;
          Ins &i = b.ins[k];
          if (i.op == Nop) continue;
          Ref root = 0;
          int64_t off = 0;
          std::fill(reads.begin(), reads.end(), 0);
          std::fill(kills.begin(), kills.end(), 0);
          if (i.op == Store) {
            int kind = access(i.b, &root, &off);
            if (kind == 0) continue;
            if (kind != 1) {   // it may write any of them: those that are read behind it are made first
              touched(kind, root, off, i.size, false, reads);
              Bits read = reads;
              for (size_t w = 0; w < nw; w++) read[w] &= after[k * nw + w];
              make(read, (int32_t)k);
              cur.erase(std::remove_if(cur.begin(), cur.end(), [&](const Wait &w) { return bit(reads, (size_t)w.place); }), cur.end());
              continue;
            }
            touched(1, root, off, i.size, true, kills);
            touched(1, root, off, i.size, false, reads);
            // those it writes a part of are made first, those it writes all of are never made
            Bits part = reads;
            for (size_t w = 0; w < nw; w++) part[w] &= ~kills[w];
            make(part, (int32_t)k);
            cur.erase(std::remove_if(cur.begin(), cur.end(), [&](const Wait &w) { return bit(kills, (size_t)w.place); }), cur.end());
            const int pl = place_of(root, off, i.size);
            if (i.sign || (!live(k, (size_t)pl) && std::find(pinned.begin(), pinned.end(), std::make_pair(bi, (int32_t)k)) == pinned.end())) {
              gone.push_back({bi, (int32_t)k});
            } else if (!stay[bi][k]) {
              gone.push_back({bi, (int32_t)k});
              cur.push_back({pl, -1, i, {{bi, (int32_t)k}}});
            }
            continue;
          }
          if (i.op == Load && i.size == 8 && i.cls == L && access(i.a, &root, &off) == 1) {
            // a read of all of a place that waits is its value
            bool got = false;
            for (const Wait &w : cur)
              if (places[w.place].root == root && places[w.place].off == off && places[w.place].size == 8 && word(w)) {
                fwd.push_back({bi, (int32_t)k, w.rec, w.ins.a});
                got = true;
              }
            if (got) continue;
          }
          if (cur.empty()) continue;
          effect(i, reads, kills);
          make(reads, (int32_t)k);
        }
        // its end
        if (b.jt == Jret || b.jt == Jhlt) cur.clear();
        out[bi] = cur;
        done[bi] = 1;
      }
      // the edges: what waits at a block's end and not at the start of the next one, where it is read
      for (int32_t bi : f.order) {
        const Blk &b = f.blk[bi];
        b.succs([&](int32_t t) {
          const Blk &q = f.blk[t];
          for (const Wait &w : out[bi]) {
            if (!bit(livein[t], (size_t)w.place)) continue;
            bool has = false;
            for (const Wait &o : in[t]) has = has || o.place == w.place;
            if (has) continue;
            if (single(b)) {
              if (!b.cold) hot(w);
              made.push_back({bi, (int32_t)b.ins.size(), -1, -1, w.place, w.rec, w.ins});
            } else {
              if (!b.cold && !q.cold) hot(w);
              if (b.eh == t || q.pad >= 0) hot(w);   // (no block goes on the way to a landing pad)
              made.push_back({-1, 0, bi, t, w.place, w.rec, w.ins});
            }
          }
        });
      }
      if (!again) break;
      if (round >= 64) return strip(), false;
    }
    // the changes
    if (gone.empty()) return false;
    changed = true;
    loc = 0;
    // the phis that are read, from the last one down to those they are made of; then they are made from the first one on
    for (const Made &md : made)
      if (md.rec >= 0) recs[md.rec].used = true;
    for (const Fwd &fw : fwd)
      if (fw.rec >= 0) recs[fw.rec].used = true;
    for (size_t k = recs.size(); k-- > 0;)
      if (recs[k].used)
        for (int s : recs[k].sub)
          if (s >= 0) recs[s].used = true;
    for (Rec &r : recs)
      if (r.used) r.to = f.newtmp(L);
    rep.resize(f.tmp.size(), 0);
    for (const Fwd &fw : fwd) {
      Ins &i = f.blk[fw.blk].ins[fw.at];
      i.op = Copy;
      i.acls = i.cls;
      i.size = 0;
      i.a = fw.rec >= 0 ? recs[fw.rec].to : fw.val;
      i.b = 0;
    }
    for (auto [bi, k] : gone) f.blk[bi].ins[k].op = Nop;
    auto address = [&](std::vector<Ins> &to, int pl) {   // (the alloc is made in the first block)
      return places[pl].off ? put(to, Add, P, places[pl].root, f.number(places[pl].off)) : places[pl].root;
    };
    auto stored = [&](std::vector<Ins> &to, const Made &md) {
      Ins i = md.ins;
      if (md.rec >= 0) i.a = recs[md.rec].to, i.b = address(to, md.place);
      to.push_back(i);
    };
    std::stable_sort(made.begin(), made.end(), [](const Made &x, const Made &y) {
      if (x.blk != y.blk) return x.blk < y.blk;
      if (x.blk < 0) return x.from != y.from ? x.from < y.from : x.to < y.to;
      return x.before < y.before;
    });
    bool blocks = false;
    size_t n = 0;
    std::vector<std::pair<int32_t, int32_t>> moved;   // an edge's new block, by the edge
    for (; n < made.size() && made[n].blk < 0;) {
      size_t e = n;
      while (e < made.size() && made[e].blk < 0 && made[e].from == made[n].from && made[e].to == made[n].to) e++;
      const int32_t from = made[n].from, to = made[n].to, ni = (int32_t)f.blk.size();
      f.blk.emplace_back();
      Blk &x = f.blk[ni], &p = f.blk[from], &q = f.blk[to];
      for (size_t k = n; k < e; k++) stored(x.ins, made[k]);
      x.jt = Jjmp, x.s1 = to, x.loc = p.loc;
      x.rare = p.cold || q.cold;
      if (p.s1 == to) p.s1 = ni;
      if (p.s2 == to) p.s2 = ni;
      for (int32_t &t : p.tab)
        if (t == to) t = ni;
      for (Phi &ph : q.phi)
        for (int32_t &pb : ph.blk)
          if (pb == from) pb = ni;
      for (int32_t &pb : q.pred)
        if (pb == from) pb = ni;
      blocks = true;
      n = e;
    }
    for (size_t e = made.size(); e-- > n;) {   // from the back of each block, so that the places stay
      Blk &b = f.blk[made[e].blk];
      size_t s = e;
      while (s > n && made[s - 1].blk == made[e].blk && made[s - 1].before == made[e].before) s--;
      std::vector<Ins> add;
      for (size_t k = s; k <= e; k++) stored(add, made[k]);
      b.ins.insert(b.ins.begin() + made[e].before, add.begin(), add.end());
      e = s;
    }
    for (Rec &r : recs) {
      if (!r.used) continue;
      Blk &b = f.blk[r.blk];
      Phi ph;
      ph.to = r.to;
      ph.cls = L;
      ph.blk = b.pred;
      for (size_t q = 0; q < b.pred.size(); q++) {
        Ref v = r.sub[q] >= 0 ? recs[r.sub[q]].to : r.val[q];
        if (r.sub[q] < 0 && !v) {   // the read at the end of that way
          Blk &pb = f.blk[b.pred[q]];
          Ins l;
          l.op = Load;
          l.cls = L;
          l.size = 8;
          l.a = address(pb.ins, r.place);
          l.to = v = f.newtmp(L);
          pb.ins.push_back(l);
        }
        ph.arg.push_back(v);
      }
      b.phi.push_back(std::move(ph));
    }
    rep.resize(f.tmp.size(), 0);
    return blocks;
  }
  // A store that every way into a block ends with goes to the block's start, of the value a phi chooses: one store for
  // several, no load of it after the join, and sides that only compute (which ifconvert turns into conditional moves).
  // Only pure instructions may follow the store on its side. Returns whether one went.
  bool sink() {
    bool any = false;
    for (int32_t bi : f.order) {
      if (f.blk[bi].pred.size() < 2 || f.blk[bi].pad >= 0) continue;
      for (int round = 0; round < 8; round++) {
        Blk &b = f.blk[bi];
        std::vector<Ins *> st;
        Ref root = 0, at = 0;
        int64_t off = 0;
        bool same = true;
        for (int32_t p : b.pred) {
          Blk &q = f.blk[p];
          if (q.jt != Jjmp || q.s1 != bi || q.eh >= 0 || q.rpo < 0 || q.rpo >= b.rpo) break;
          Ins *s = nullptr;
          for (size_t k = q.ins.size(); k-- > 0 && !s;) {
            Ins &i = q.ins[k];
            if (i.op == Store && i.sign) break;   // (a `dead` marker is no value to choose)
            if (i.op == Store) s = &i;
            else if (i.op != Nop && !pure(i.op)) break;
          }
          Ref r = 0;
          int64_t o = 0;
          if (!s || isfp(s->cls) || !where(s->b, &r, &o) || (r > 0 && !dominates(r, bi))) break;
          uint8_t cls = s->size == 8 ? L : W;
          if (s->a > 0 && f.tmp[s->a].cls != cls) break;
          if (s->a < 0 && !f.isnum(s->a) && cls != P) break;
          if (!st.empty() && (r != root || o != off || s->size != st[0]->size || s->cls != st[0]->cls)) break;
          if (!st.empty() && s->a != st[0]->a) same = false;
          if (at == 0 && (s->b < 0 || dominates(s->b, bi))) at = s->b;
          root = r, off = o;
          st.push_back(s);
        }
        if (st.size() != b.pred.size()) break;
        if (at == 0 && root > 0 && off == 0) at = root;
        if (at == 0 && root < 0) break;   // (a symbol's address that only the sides made)
        Ins store = *st[0];
        if (!same || (store.a > 0 && !dominates(store.a, bi))) {
          Phi phi;
          phi.cls = store.size == 8 ? L : W;
          phi.blk = b.pred;
          for (Ins *s : st) phi.arg.push_back(s->a);
          phi.to = store.a = f.newtmp(phi.cls);
          rep.resize(f.tmp.size(), 0);
          b.phi.push_back(phi);
        }
        for (Ins *s : st) s->op = Nop;
        std::vector<Ins> head;
        if (at == 0) {
          loc = store.loc;
          at = put(head, Add, P, root, f.number(off));
          rep.resize(f.tmp.size(), 0);
        }
        store.b = at;
        head.push_back(store);
        b.ins.insert(b.ins.begin(), head.begin(), head.end());
        place(f);
        any = changed = true;
      }
    }
    return any;
  }
  void gvn() {
    size_t all = 64;   // (a power of two; a small function needs no large table)
    for (const Blk &b : f.blk)
      while (all < b.ins.size() * 2 && all < 1024) all *= 2;
    table.assign(all, -1);
    held.assign(f.blk.size(), {});
    pheld.assign(f.blk.size(), {});
    made.clear();
    locals();
    for (int32_t bi : f.order) {
      Blk &b = f.blk[bi];
      enter(bi);
      for (Phi &p : b.phi) {
        Ref one = 0;
        bool same = true;
        for (size_t k = 0; k < p.arg.size(); k++) {
          Ref &r = p.arg[k];
          r = find(r, p.cls);
          if (p.cls == W && r > 0) {
            const int is = known_on_edge(r, p.blk[k], bi);
            if (is == 0) r = f.number(0);
            else if (is == 1 && (bits(r) & 0xffffffffull) <= 1) r = f.number(1);
          }
          if (r == p.to) continue;
          if (one == 0) one = r;
          else if (one != r) same = false;
        }
        // (an argument along a back edge may be replaced later, which only leaves a phi that is not needed)
        if (same && one && (one < 0 || f.tmp[one].blk != bi || f.tmp[one].ins < 0) && dominates(one, bi)) rep[p.to] = one;
      }
      b.phi.erase(std::remove_if(b.phi.begin(), b.phi.end(), [&](Phi &p) { return rep[p.to] != 0; }), b.phi.end());
      // Deduplicate identical phis in the same block.
      for (size_t pi = 0; pi < b.phi.size(); pi++) {
        const Phi &p = b.phi[pi];
        if (rep[p.to]) continue;
        for (size_t pj = 0; pj < pi; pj++) {
          const Phi &q = b.phi[pj];
          if (rep[q.to] || q.cls != p.cls || q.blk != p.blk || q.arg != p.arg) continue;
          rep[p.to] = q.to;
          changed = true;
          break;
        }
      }
      b.phi.erase(std::remove_if(b.phi.begin(), b.phi.end(), [&](Phi &p) { return rep[p.to] != 0; }), b.phi.end());
      for (size_t k = 0; k < b.ins.size(); k++) {
        Ins &i = b.ins[k];
        i.a = find(i.a, uclass(i, false));
        i.b = find(i.b, uclass(i, true));
        if (i.op == Select) {
          i.aux = find(i.aux, W);
          // (a branch that this block is behind has decided it: the width of bitscans(), where the value was tested against 0)
          if (const int is = f.isnum(i.aux) ? (int32_t)f.num(i.aux) != 0 : i.aux > 0 ? known(i.aux, bi) : -1; is >= 0) {
            rep[i.to] = is ? i.a : i.b;
            i.op = Nop;
            continue;
          }
        }
        if (i.op == Maskstore) i.aux = find(i.aux, X);
        if (i.op == Call) {
          CallInfo &c = f.calls[i.aux];
          c.env = find(c.env);
          for (Arg &a : c.args) {
            a.r = find(a.r, a.type >= 0 ? P : a.cls);
            if (a.type >= 0 && m) a.parts = parts(a.r, (int64_t)m->types[a.type].size);
          }
          barrier();
          continue;
        }
        if (i.op == Load)
          if (Ref r = forward(i, bi)) {
            rep[i.to] = r;
            i.op = Nop;
            continue;
          } else if (shift) {
            shifted(bi, k--);   // (the shift is next)
            continue;
          }
        memory(i);
        if (!pure(i.op)) continue;
        if (Ref r = simplify(i)) {
          rep[i.to] = r;
          i.op = Nop;
          continue;
        }
        if (i.op == Alloc) continue;
        uint64_t key = i.op | (uint64_t)i.cls << 8 | (uint64_t)i.cc << 16 | (uint64_t)i.acls << 24 | (uint64_t)i.size << 32 | (uint64_t)i.sign << 40;
        if (ents.size() > table.size()) {
          table.assign(table.size() * 4, -1);
          for (size_t e = 0; e < ents.size(); e++) link((int32_t)e);
        }
        bool hit = false;
        int32_t aux = i.op == Vec || i.op == Select || i.op == Tlv ? i.aux : 0;
        for (int32_t e = table[slot(key, i.a, i.b)]; e >= 0; e = ents[e].next) {
          Ent &x = ents[e];
          if (x.key == key && x.aux == aux && x.a == i.a && x.b == i.b && dominates(x.to, bi) && ((i.cls != Y && i.cls != Z) || f.blk[f.tmp[x.to].blk].wide == b.wide)) {   // (a Y or Z does not leave its loop)
            rep[i.to] = x.to;
            i.op = Nop;
            hit = true;
            break;
          }
        }
        if (hit) continue;
        ents.push_back({key, i.a, i.b, i.to, -1, aux});
        link((int32_t)ents.size() - 1);
      }
      held[bi] = now;
      if (partial) pheld[bi] = pnow;
      if (b.jarg) {
        b.jarg = find(b.jarg, b.jt == Jret && f.rettype < 0 ? f.ret : (uint8_t)W);
        if (b.jt == Jnz) {
          const int is = f.isnum(b.jarg) ? (int32_t)f.num(b.jarg) != 0 : known(b.jarg, bi);
          if (is >= 0) {
            int32_t s = is ? b.s1 : b.s2, o = s == b.s1 ? b.s2 : b.s1;
            b.jt = Jjmp;
            b.s1 = s;
            b.s2 = -1;
            b.jarg = 0;
            changed = changed || o != s;
          } else if (b.s1 == b.s2) {
            b.jt = Jjmp;
            b.s2 = -1;
            b.jarg = 0;
          } else
            for (int32_t s : {b.s1, b.s2})
              if (f.blk[s].pred.size() == 1) went[b.jarg].push_back({s, s == b.s1});
        }
      }
    }
    // the arguments along back edges, and of blocks reached by a jump that is now decided
    for (int32_t bi : f.order)
      for (Phi &p : f.blk[bi].phi)
        for (size_t k = 0; k < p.arg.size(); k++) {
          Ref &r = p.arg[k];
          r = find(r, p.cls);
          if (p.cls == W && r > 0) {
            const int is = known_on_edge(r, p.blk[k], bi);
            if (is == 0) r = f.number(0);
            else if (is == 1 && (bits(r) & 0xffffffffull) <= 1) r = f.number(1);
          }
        }
  }
  bool changed = false;
  // What branches decide: the blocks that only the one side of a jnz leads to, by its condition. A bounds check that is made again behind
  // itself, on numbers that came from memory, is such a branch.
  struct Went {
    int32_t b;
    bool is;
  };
  std::unordered_map<Ref, std::vector<Went>> went;
  int known(Ref c, int32_t b) const {   // 1, 0 or -1: not known
    auto it = went.find(c);
    if (it != went.end())
      for (const Went &w : it->second)
        if (inside(w.b, b)) return w.is;
    return -1;
  }
  int known_on_edge(Ref c, int32_t pred, int32_t succ) const {
    if (c <= 0) return -1;
    const int is = known(c, pred);
    if (is >= 0) return is;
    const Blk &pb = f.blk[pred];
    if (pb.jt == Jnz && pb.jarg == c && pb.s1 != pb.s2 && (pb.s1 == succ) != (pb.s2 == succ))
      return pb.s1 == succ ? 1 : 0;
    return -1;
  }
  static bool pure(uint8_t op) {
    switch (op) {
      case Nop: case Load: case Vload: case Store: case Call: case Vastart: case Ehptr: case Ehsel: case Callhi: case Rethi: case Blit: case Xadd: case Cmpxchg0: case Cmpxchg1: case Maskload: case Maskstore: return false;
    }
    return true;
  }
  size_t slot(uint64_t key, Ref a, Ref b) {
    uint64_t h = key * 0x9E3779B97F4A7C15ull ^ (uint64_t)(uint32_t)a * 0xff51afd7ed558ccdull ^ (uint64_t)(uint32_t)b * 0xc4ceb9fe1a85ec53ull;
    return (h ^ (h >> 32)) & (table.size() - 1);
  }
  void link(int32_t e) {
    size_t k = slot(ents[e].key, ents[e].a, ents[e].b);
    ents[e].next = table[k];
    table[k] = e;
  }
  bool dominates(Ref r, int32_t b) {
    if (r <= 0) return true;
    const Blk &p = f.blk[f.tmp[r].blk], &q = f.blk[b];
    return p.dpre <= q.dpre && q.dpre < p.dpost;
  }

  // Divisions by a constant: a multiplication by its inverse (Hacker's Delight, 10).
  void divisions(const Options &opt) {
    for (int32_t bi : f.order) {
      std::vector<Ins> out;
      Blk &b = f.blk[bi];
      bool any = false;
      for (Ins &i : b.ins)
        if (i.op >= Div && i.op <= Urem && !isfp(i.cls) && f.isnum(i.b)) any = true;
      if (!any) continue;
      for (Ins &i : b.ins) {
        loc = i.loc;
        if (!(i.op >= Div && i.op <= Urem) || isfp(i.cls) || !f.isnum(i.b) || !divide(i, out, opt, b.depth)) out.push_back(i);
      }
      b.ins = std::move(out);
      for (size_t k = 0; k < b.ins.size(); k++)
        if (b.ins[k].to) {
          f.tmp[b.ins[k].to].blk = bi;
          f.tmp[b.ins[k].to].ins = (int32_t)k;
        }
    }
  }
  int32_t loc = 0;   // of the division
  Ref put(std::vector<Ins> &out, uint8_t op, uint8_t cls, Ref a, Ref b, Ref to = 0) {
    Ins i;
    i.op = op;
    i.cls = i.acls = cls;
    i.a = a;
    i.b = b;
    i.to = to ? to : f.newtmp(cls);
    i.loc = loc;
    out.push_back(i);
    return i.to;
  }
  Ref ext(std::vector<Ins> &out, Ref a, bool sign) {
    Ref r = put(out, Ext, L, a, 0);
    out.back().size = 4;
    out.back().sign = sign;
    return r;
  }
  bool divide(const Ins &i, std::vector<Ins> &out, const Options &opt, int depth) {
    bool w = i.cls == W, sg = i.op == Div || i.op == Rem, rem = i.op == Rem || i.op == Urem;
    int n = w ? 32 : 64, sh;
    int64_t d = trunc(f.num(i.b), i.cls);
    uint64_t ud = w ? (uint32_t)d : (uint64_t)d;
    if (ud < 2 || (sg && d < 2)) return false;   // (0, 1, -1 and negative divisors)
    // Non-power-of-two magic multiply adds ~18 B vs idiv (~3 B) while saving ~20 cycles.
    if (!(sg && pow2(d, &sh)) && !(!sg && pow2((int64_t)ud, &sh))) {
      if (!profitable(opt, {20, 18, depth})) return false;
    }
    Ref x = i.a, q;
    Ref qto = rem ? 0 : i.to;
    if (sg && pow2(d, &sh)) {
      // the bias of a negative x: its sign bits shifted into the low part
      Ref s = sh == 1 ? x : put(out, Sar, i.cls, x, f.number(n - 1));
      Ref z = put(out, Shr, i.cls, s, f.number(n - sh));
      Ref y = put(out, Add, i.cls, x, z);
      if (rem) {
        Ref m = put(out, And, i.cls, y, f.number(-d));
        put(out, Sub, i.cls, x, m, i.to);
        return true;
      }
      put(out, Sar, i.cls, y, f.number(sh), i.to);
      return true;
    }
    if (!sg && pow2((int64_t)ud, &sh)) return false;   // (simplify's)
    if (sg) {
      // M = ceil(2^(n-1+s) / d) with the smallest s that is exact for all x
      unsigned __int128 two = (unsigned __int128)1 << (n - 1), nc = two - 1 - two % ud;
      int p = n - 1;
      unsigned __int128 pw;
      do {
        p++;
        pw = (unsigned __int128)1 << p;
      } while (pw <= nc * (ud - (uint64_t)(pw % ud)));
      uint64_t M = (uint64_t)((pw + ud - (uint64_t)(pw % ud)) / ud);
      int s = p - n;
      if (w && P == L) {
        int64_t mm = (int64_t)(int32_t)(uint32_t)M;
        Ref xl = ext(out, x, true);
        Ref h = put(out, Mul, L, xl, f.number(mm));
        if (mm < 0) {   // the product lacks x * 2^32
          h = put(out, Sar, L, h, f.number(32));
          h = put(out, Add, W, h, x);
          if (s) h = put(out, Sar, W, h, f.number(s));
        } else
          h = put(out, Sar, L, h, f.number(32 + s));
        Ref t = put(out, Shr, W, x, f.number(31));
        q = put(out, Add, W, h, t, qto);
      } else {
        int64_t mm = trunc((int64_t)M, i.cls);
        Ref h = put(out, Mulh, i.cls, x, f.number(mm));
        out.back().sign = true;
        if (mm < 0) h = put(out, Add, i.cls, h, x);
        if (s) h = put(out, Sar, i.cls, h, f.number(s));
        Ref t = put(out, Shr, i.cls, x, f.number(n - 1));
        q = put(out, Add, i.cls, h, t, qto);
      }
    } else {
      // an inverse of n + 1 bits needs an addition that may overflow, unless d is even
      int l = 64 - __builtin_clzll(ud - 1);
      unsigned __int128 lo = 0, hi = 0;
      if (l == 64) return false;
      unsigned __int128 one = 1;
      if (n + l >= 127) return false;
      lo = (one << (n + l)) / ud;
      hi = ((one << (n + l)) + (one << l)) / ud;
      int s = l;
      while (s > 0 && lo / 2 < hi / 2) lo /= 2, hi /= 2, s--;
      if (hi >> n) return w ? wide(i, out, x, ud, l, qto, rem) : false;
      uint64_t M = (uint64_t)hi;
      if (w && P == L) {
        Ref xl = ext(out, x, false);
        // (M has up to 32 bits: the product is exact in 64)
        Ref h = put(out, Mul, L, xl, f.number((int64_t)M));
        q = put(out, Shr, L, h, f.number(32 + s), qto && f.tmp[qto].cls == L ? qto : 0);
        if (qto) {
          put(out, Ext, W, q, 0, qto);   // (a w value: the low half)
          out.back().size = 4;
          out.back().sign = false;
          return true;
        }
      } else {
        Ref h = put(out, Mulh, i.cls, x, f.number(trunc((int64_t)M, i.cls)));
        out.back().sign = false;
        q = put(out, Shr, i.cls, h, f.number(s), qto);
      }
    }
    if (rem) {
      Ref m = put(out, Mul, i.cls, q, f.number(d));
      put(out, Sub, i.cls, x, m, i.to);
    }
    return true;
  }
  // w: the inverse has 33 bits: q = (((x - h) >> 1) + h) >> (l - 1), h the high half of the product with its low 32
  bool wide(const Ins &i, std::vector<Ins> &out, Ref x, uint64_t ud, int l, Ref qto, bool rem) {
    uint64_t M = (uint64_t)((((unsigned __int128)1 << (32 + l)) + ud - 1) / ud) & 0xffffffffull;
    Ref h;
    if (P == W) h = put(out, Mulh, W, x, f.number(trunc((int64_t)M, W)));
    else {
      h = put(out, Mul, L, ext(out, x, false), f.number((int64_t)M));
      h = put(out, Shr, L, h, f.number(32));
    }
    Ref t = put(out, Sub, W, x, h);
    t = put(out, Shr, W, t, f.number(1));
    t = put(out, Add, W, t, h);
    Ref q = put(out, Shr, W, t, f.number(l - 1), qto);
    if (rem) {
      Ref m = put(out, Mul, W, q, f.number((int64_t)(int32_t)ud));
      put(out, Sub, W, x, m, i.to);
    }
    return true;
  }

  // r64: a register has a w value with its sign extended to 64 bits. So a use of a w value as a long needs its zero extension, and a use of
  // a long as a w value the sign extension of its low half where the instruction reads more than that: they become instructions. An
  // extension that the register has already goes. After this the class of an operand means nothing.
  void widths() {
    std::vector<Ins> out;
    std::vector<std::pair<Ref, Ref>> had;   // of this block: what was extended (as a long from w: positive), and to what
    auto fit = [&](Ref r, uint8_t c, bool all) -> Ref {   // all: the high half is read as well
      if (r <= 0 || isfp(c) || isfp(f.tmp[r].cls) || f.tmp[r].cls == c || c == X) return r;
      if (c == L ? !(bits(r) & 0x80000000ull) : !all || !(bits(r) & ~0x7fffffffull)) return r;
      for (auto &h : had)
        if (h.first == r) return h.second;
      Ref x = put(out, Ext, c, r, 0);
      out.back().size = 4;
      out.back().sign = c == W;
      had.emplace_back(r, x);
      return x;
    };
    size_t nt = f.tmp.size();
    std::vector<Ref> same(nt, 0);
    for (int32_t bi : f.order) {
      Blk &b = f.blk[bi];
      out.clear();
      had.clear();
      // (bits() reads the definitions by their places: those in this block are the old ones until its end)
      for (size_t k = 0; k < b.ins.size(); k++) {
        Ins i = b.ins[k];
        loc = i.loc;
        if (b.eh >= 0 && k + 1 == b.ins.size()) edge(b.eh, bi, fit);
        if (i.op == Nop || i.op == Ehptr || i.op == Ehsel) {
          out.push_back(i);
          continue;
        }
        if (i.op == Call) {
          i.a = fit(i.a, L, true);
          CallInfo &c = f.calls[i.aux];
          c.env = fit(c.env, L, true);
          for (Arg &a : c.args) a.r = fit(a.r, a.type >= 0 ? (uint8_t)L : a.cls, true);
          out.push_back(i);
          continue;
        }
        bool all = i.op == Cmp || i.op == Cmpxchg0 || (i.op == And && !(f.isnum(i.b) && (f.num(i.b) & 0xffffffffll) >> 31 == 0)) || i.op == Or || i.op == Xor;
        i.a = fit(i.a, uclass(i, false), all);
        if (i.op == Sar || i.op == Shr || i.op == Shl) ;   // (the count: its low bits)
        else i.b = fit(i.b, uclass(i, true), all);
        out.push_back(i);
        if (i.op == Ext && i.size == 4 && i.a > 0 && i.cls == L && f.tmp[i.a].cls == W && (i.sign || !(bits(i.a) & 0x80000000ull))) same[i.to] = i.a;
      }
      loc = b.loc;
      if (b.jarg > 0 && b.jt == Jnz) b.jarg = fit(b.jarg, W, true);
      if (b.jarg > 0 && b.jt == Jret) b.jarg = fit(b.jarg, f.rettype >= 0 ? (uint8_t)L : f.ret, true);
      b.succs([&](int32_t s) {
        if (s != b.eh) edge(s, bi, fit);
      });
      b.ins = out;
      for (size_t k = 0; k < b.ins.size(); k++)
        if (Ref r = b.ins[k].to; r > 0 && b.ins[k].op != Nop) f.tmp[r].blk = bi, f.tmp[r].ins = (int32_t)k;
    }
    auto to = [&](Ref &r) {
      while (r > 0 && (size_t)r < nt && same[r]) r = same[r];
    };
    for (int32_t bi : f.order) {
      Blk &b = f.blk[bi];
      for (Phi &p : b.phi)
        for (Ref &r : p.arg) to(r);
      for (Ins &i : b.ins) {
        to(i.a), to(i.b);
        if (i.op == Call) {
          to(f.calls[i.aux].env);
          for (Arg &a : f.calls[i.aux].args) to(a.r);
        }
      }
      to(b.jarg);
    }
  }
  template <class F> void edge(int32_t s, int32_t from, F fit) {
    for (Phi &p : f.blk[s].phi)
      for (size_t a = 0; a < p.blk.size(); a++)
        if (p.blk[a] == from) p.arg[a] = fit(p.arg[a], p.cls, true);
  }
};

// Removes the arguments of phis for edges that went.
void repair(Fn &f) {
  build_cfg(f);
}

// Where the temporaries are made.
void place(Fn &f) {
  for (int32_t bi : f.order) {
    Blk &b = f.blk[bi];
    for (const Phi &p : b.phi) f.tmp[p.to].blk = bi, f.tmp[p.to].ins = -1;
    for (size_t k = 0; k < b.ins.size(); k++)
      if (Ref r = b.ins[k].to; r > 0 && b.ins[k].op != Nop) f.tmp[r].blk = bi, f.tmp[r].ins = (int32_t)k;
  }
}

// Instruction scheduling: reorder one block's instructions so independent work fills the
// latency of the work it waits on. Pure scalar and vector instructions (no side effects)
// move, and only within a run between calls; loads, stores, gathers and the other effects
// keep their relative order through a chain, and every use keeps its definition ahead of it.
// The choice is by critical-path height, then the original order, with a per-architecture
// issue width and rough latencies. SSA needs no anti- or output dependences: each temporary
// is made once.
static void schedule(Fn &f, const Options &opt) {
  if (!opt.schedule) return;
  const int width = opt.arch == X64 || opt.arch == A64 ? 4 : 2;
  auto latency = [](const Ins &i) -> int {
    switch (i.op) {
      case Div: case Rem: case Udiv: case Urem: return 20;
      case Fsqrt: return 15;
      case Load: return 4;
      case Mul: case Mulh: case Bsf: return 3;
      case Add: case Sub: case Fmin: case Fmax: case Fround: case Fma:
      case Exts: case Truncd: case Ftosi: case Ftoui: case Sitof: case Uitof: case Cast: return 4;
      case Vec: return i.cc == VDiv ? 12 : i.cc == VShl || i.cc == VShr || i.cc == VSar || i.cc == VBcast ||
                                              i.cc == VLow || i.cc == VConst || i.cc == VHalf ? 1 : 4;
      default: return 1;
    }
  };
  auto movable = [](const Ins &i) {
    if (i.op == Vec) return i.cc != VGather;   // pure vector work moves; a gather reads memory
    if (i.cls > D) return false;   // block copies keep their order
    switch (i.op) {
      case Nop: case Load: case Vload: case Store: case Call: case Vastart: case Ehptr: case Ehsel:
      case Callhi: case Rethi: case Blit: case Xadd: case Cmpxchg0: case Cmpxchg1:
      case Maskload: case Maskstore: case Alloc: case Tlv: return false;
      default: return true;
    }
  };
  auto operand = [](const Ins &i, int k) -> Ref {
    if (k == 0) return i.a;
    if (k == 1) return i.b;
    return i.op == Select || i.op == Fma || (i.op == Vec && i.cc == VFma) || i.op == Maskstore ? (Ref)i.aux : 0;   // the condition, an addend, or a maskstore's value (Tlv's aux is not a Ref)
  };
  for (int32_t bi : f.order) {
    Blk &b = f.blk[bi];
    if (b.eh >= 0 || b.pad >= 0 || b.ins.size() < 3) continue;
    // Schedule each run between calls; the calls stay where they are.
    std::vector<Ins> out;
    size_t run = 0;
    auto flush = [&](size_t upto) {
      if (upto - run < 2) {   // too few to bother: keep as written, dropping Nops
        for (size_t k = run; k < upto; k++) if (b.ins[k].op != Nop) out.push_back(b.ins[k]);
        return;
      }
      const size_t n = upto - run;
      std::vector<Ins> ins;
      for (size_t k = run; k < upto; k++) if (b.ins[k].op != Nop) ins.push_back(b.ins[k]);
      const size_t m = ins.size();
      if (m < 2) { for (auto &i : ins) out.push_back(i); return; }
      std::unordered_map<Ref, size_t> def;
      for (size_t k = 0; k < m; k++) if (ins[k].to > 0) def[ins[k].to] = k;
      std::vector<std::vector<size_t>> pred(m), succ(m);
      auto edge = [&](size_t p, size_t q) {
        if (p != q && std::find(succ[p].begin(), succ[p].end(), q) == succ[p].end()) {
          succ[p].push_back(q); pred[q].push_back(p);
        }
      };
      for (size_t k = 0; k < m; k++)
        for (int o = 0; o < 3; o++)
          if (Ref r = operand(ins[k], o); r > 0) {
            auto it = def.find(r);
            if (it != def.end()) edge(it->second, k);
          }
      // Memory effects keep their relative order; pure work floats around them.
      for (size_t k = 0; k < m; k++)
        if (!movable(ins[k])) {
          for (size_t j = k + 1; j < m; j++)
            if (!movable(ins[j])) { edge(k, j); break; }
        }
      std::vector<int> height(m, 0);
      for (size_t k = m; k-- > 0;) {
        int h = 0;
        for (size_t s : succ[k]) h = std::max(h, latency(ins[s]) + height[s]);
        height[k] = h;
      }
      std::vector<int> cycle(m, -1);
      std::vector<Ins> sched;
      int cur = 0;
      for (size_t left = m; left > 0;) {
        std::vector<size_t> ready;
        // An instruction may float at most 3 original positions ahead of the earliest unscheduled
        // one: unbounded floating stretches a result's live range and spills (matmul's unrolled
        // loop paid three extra reloads per (i, j) pair for it).
        size_t first = m;
        for (size_t k = 0; k < m; k++) if (cycle[k] < 0) { first = k; break; }
        for (size_t k = 0; k < m; k++) {
          if (cycle[k] >= 0 || k > first + 3) continue;
          bool ok = true;
          for (size_t p : pred[k])
            if (cycle[p] < 0 || cur < cycle[p] + latency(ins[p])) { ok = false; break; }
          if (ok) ready.push_back(k);
        }
        std::sort(ready.begin(), ready.end(), [&](size_t x, size_t y) {
          return height[x] != height[y] ? height[x] > height[y] : x < y;
        });
        const size_t issued = std::min(ready.size(), (size_t)width);
        for (size_t t = 0; t < issued; t++) { cycle[ready[t]] = cur; sched.push_back(ins[ready[t]]); }
        left -= issued;
        if (issued == 0) {   // waiting on a latency: jump to the next cycle where some node frees
          int next = -1;
          for (size_t k = 0; k < m; k++) {
            if (cycle[k] >= 0) continue;
            int earliest = 0; bool blocked = false;
            for (size_t p : pred[k])
              if (cycle[p] < 0) blocked = true;
              else earliest = std::max(earliest, cycle[p] + latency(ins[p]));
            if (!blocked && earliest > cur && (next < 0 || earliest < next)) next = earliest;
          }
          cur = next < 0 ? cur + 1 : next;
        } else cur++;
      }
      for (auto &i : sched) out.push_back(i);
    };
    for (size_t k = 0; k <= b.ins.size(); k++)
      if (k == b.ins.size() || b.ins[k].op == Call) {
        flush(k);
        if (k < b.ins.size()) out.push_back(b.ins[k]);
        run = k + 1;
      }
    b.ins = std::move(out);
  }
  place(f);
}

// What a loop computes anew each time from values that are made before it goes to the block before the loop: `i * 48` in the loop over j.
// Only operations that cannot fail and have no effect, as they are then done even when the loop does not come to them; and only where one
// block leads to the loop's first one and nowhere else. A loop in a loop: the inner one first, so that a value leaves both.
bool hoist(Fn &f) {
  auto dom = [&](int32_t a, int32_t b) { return f.blk[a].dpre <= f.blk[b].dpre && f.blk[b].dpre < f.blk[a].dpost; };
  bool any = false;
  for (size_t k = f.order.size(); k-- > 0;) {
    const int32_t bi = f.order[k];
    Blk &b = f.blk[bi];
    const int32_t h = b.loop;
    if (h < 0 || b.pad >= 0) continue;
    int32_t pre = -1, outside = 0;
    for (int32_t p : f.blk[h].pred)
      if (!dom(h, p)) pre = p, outside++;
    if (outside != 1 || f.blk[pre].jt != Jjmp || f.blk[pre].s1 != h || f.blk[pre].eh >= 0 || f.blk[pre].rpo < 0) continue;
    // made before the loop: a number, or what is made in a block that the loop's first one comes after
    auto before = [&](Ref r) { return r <= 0 || (f.tmp[r].blk != h && f.tmp[r].blk >= 0 && dom(f.tmp[r].blk, h)); };
    bool here = false;
    for (Ins &i : b.ins) {
      switch (i.op) {
        case Add: case Sub: case Neg: case Mul: case And: case Or: case Xor: case Sar: case Shr: case Shl: case Ext: case Exts: case Truncd:
        case Sitof: case Uitof: case Cast: case Mulh: case Fsqrt: case Fround: case Fmin: case Fmax: break;   // (not a comparison: it is one instruction with the jump that it is for)
        default: continue;
      }
      if (i.to <= 0 || i.cls >= X || (i.a <= 0 && i.b <= 0) || !before(i.a) || !before(i.b)) continue;
      f.blk[pre].ins.push_back(i);
      f.tmp[i.to].blk = pre;
      i = Ins();
      i.op = Nop;
      here = true;
    }
    if (!here) continue;
    b.ins.erase(std::remove_if(b.ins.begin(), b.ins.end(), [](const Ins &i) { return i.op == Nop; }), b.ins.end());
    any = true;
  }
  if (any) place(f);
  return any;
}

// A value that is a count of the loop times a number, plus what is made before the loop, gets a count of its own that takes the step
// each time: `b + (k * 48 + j) * 8` in the loop over k is a pointer that 384 is added to. Only where the loop has one block before it and one
// jump back, the count steps by a number, and three or more instructions of the loop go for it; three such values a loop at most (each
// holds a register). The arithmetic wraps as the instructions' own does, so the values are the same.
bool reduce(Fn &f) {
  auto dom = [&](int32_t a, int32_t b) { return f.blk[a].dpre <= f.blk[b].dpre && f.blk[b].dpre < f.blk[a].dpost; };
  struct Form {   // scale * count + c + the sum of inv's values times their numbers
    bool ok = false;
    int64_t scale = 0, c = 0;
    int n = 0;   // the instructions of the loop in it that the count is in
    std::vector<std::pair<Ref, int64_t>> inv;
  };
  bool any = false, counted = false;
  std::vector<int32_t> mine, part;
  std::vector<Ref> touched;
  for (size_t at = f.order.size(); at-- > 0;) {
    const int32_t h = f.order[at];
    if (f.blk[h].loop != h || f.blk[h].pad >= 0) continue;
    if (!counted) counted = true, count_uses(f), part.assign(f.tmp.size(), 0);
    int32_t pre = -1, latch = -1, outside = 0, inside = 0;
    for (int32_t p : f.blk[h].pred)
      if (dom(h, p)) latch = p, inside++;
      else pre = p, outside++;
    if (outside != 1 || inside != 1 || f.blk[pre].jt != Jjmp || f.blk[pre].s1 != h || f.blk[pre].eh >= 0 || f.blk[pre].rpo < 0) continue;
    auto before = [&](Ref r) { return r <= 0 || (f.tmp[r].blk != h && f.tmp[r].blk >= 0 && dom(f.tmp[r].blk, h)); };
    auto def = [&](Ref r) -> const Ins * {   // the instruction of this loop that makes r
      if (r <= 0 || f.tmp[r].ins < 0 || f.tmp[r].blk < 0 || f.blk[f.tmp[r].blk].loop != h) return nullptr;
      const Ins &i = f.blk[f.tmp[r].blk].ins[(size_t)f.tmp[r].ins];
      return i.to == r ? &i : nullptr;
    };
    // the count: a phi of the first block, which the jump back brings itself plus a number to
    Ref iv = 0, start = 0, next = 0;
    int64_t step = 0;
    uint8_t cls = None;
    for (const Phi &p : f.blk[h].phi) {
      if (p.arg.size() != 2 || p.cls > L) continue;
      const size_t l = p.blk[0] == latch ? 0 : 1;
      const Ins *d = def(p.arg[l]);
      if (p.blk[l] != latch || p.blk[1 - l] != pre || !d || d->cls != p.cls) continue;
      if (d->op == Add && d->a == p.to && f.isnum(d->b)) step = f.num(d->b);
      else if (d->op == Add && d->b == p.to && f.isnum(d->a)) step = f.num(d->a);
      else if (d->op == Sub && d->a == p.to && f.isnum(d->b)) step = (int64_t)(0 - (uint64_t)f.num(d->b));
      else continue;
      iv = p.to, start = p.arg[1 - l], next = p.arg[l], cls = p.cls;
      break;
    }
    if (!iv || !step) continue;
    auto mul = [](int64_t a, int64_t b) { return (int64_t)((uint64_t)a * (uint64_t)b); };
    auto add = [](int64_t a, int64_t b) { return (int64_t)((uint64_t)a + (uint64_t)b); };
    auto form = [&](auto &&self, Ref r, int depth) -> Form {
      Form x;
      if (!r) return x;
      if (r == iv) return x.ok = true, x.scale = 1, x;
      if (before(r)) {
        x.ok = true;
        if (f.isnum(r)) x.c = f.num(r);
        else x.inv.emplace_back(r, 1);
        return x;
      }
      const Ins *d = def(r);
      if (!d || d->cls != cls || depth > 8) return x;
      auto plus = [&](Form a, const Form &b, int64_t k) {   // a + k * b
        a.ok = a.ok && b.ok;
        a.scale = add(a.scale, mul(k, b.scale)), a.c = add(a.c, mul(k, b.c)), a.n += b.n;
        for (auto t : b.inv) a.inv.emplace_back(t.first, mul(k, t.second));
        return a;
      };
      auto times = [&](Form a, int64_t k) {
        a.scale = mul(a.scale, k), a.c = mul(a.c, k);
        for (auto &t : a.inv) t.second = mul(t.second, k);
        return a;
      };
      switch (d->op) {
        case Add: x = plus(self(self, d->a, depth + 1), self(self, d->b, depth + 1), 1); break;
        case Sub: x = plus(self(self, d->a, depth + 1), self(self, d->b, depth + 1), -1); break;
        case Neg: x = times(self(self, d->a, depth + 1), -1); break;
        case Copy: x = self(self, d->a, depth + 1); break;
        case Mul:
          if (f.isnum(d->b)) x = times(self(self, d->a, depth + 1), f.num(d->b));
          else if (f.isnum(d->a)) x = times(self(self, d->b, depth + 1), f.num(d->a));
          break;
        case Shl:
          if (f.isnum(d->b) && f.num(d->b) >= 0 && f.num(d->b) < (cls == L ? 64 : 32)) x = times(self(self, d->a, depth + 1), (int64_t)((uint64_t)1 << f.num(d->b)));
          break;
        default: break;
      }
      if (x.ok && x.scale) x.n++;
      if (x.inv.size() > 3) x.ok = false;
      return x;
    };
    // the values of the loop that such a sum is not only a part of: something else reads them too
    mine.clear();
    for (int32_t bi : f.order)
      if (f.blk[bi].loop == h) mine.push_back(bi);
    bool worth = false;
    for (int32_t bi : mine)
      for (const Ins &i : f.blk[bi].ins) worth = worth || ((i.op == Mul || i.op == Shl) && i.cls == cls);
    if (!worth) continue;
    touched.clear();
    for (int32_t bi : mine)
      for (const Ins &i : f.blk[bi].ins) {
        if (i.to <= 0 || i.cls != cls || !(i.op == Add || i.op == Sub || i.op == Neg || i.op == Copy || i.op == Mul || i.op == Shl) || !form(form, i.to, 0).ok) continue;
        for (Ref r : {i.a, i.b})
          if (r > 0) part[(size_t)r]++, touched.push_back(r);
      }
    auto read = [&](Ref r) { return f.tmp[r].nuse > part[(size_t)r]; };
    struct New {
      int32_t blk, ins;
      Form x;
    };
    std::vector<New> news;
    for (int32_t bi : mine) {
      const Blk &b = f.blk[bi];
      for (size_t k = 0; k < b.ins.size() && news.size() < 3; k++) {
        const Ins &i = b.ins[k];
        if (i.op == Nop || i.to <= 0 || i.to == next || i.cls != cls || !read(i.to)) continue;
        Form x = form(form, i.to, 0);
        if (x.ok && x.scale && x.n >= 3) news.push_back({bi, (int32_t)k, std::move(x)});
      }
    }
    for (Ref r : touched) part[(size_t)r] = 0;
    if (news.empty()) continue;
    std::vector<Ins> steps;
    std::vector<std::pair<Ref, Ref>> now;   // what was read, and its count
    for (const New &w : news) {
      Ins &old = f.blk[w.blk].ins[(size_t)w.ins];
      auto put = [&](uint8_t op, Ref a, Ref b) {
        Ins i;
        i.op = op, i.cls = i.acls = cls, i.a = a, i.b = b, i.to = f.newtmp(cls);
        i.loc = old.loc;
        f.blk[pre].ins.push_back(i);
        f.tmp[i.to].blk = pre;
        return i.to;
      };
      // its first value, in the block before the loop
      Ref v = f.isnum(start) ? f.number(add(mul(f.num(start), w.x.scale), w.x.c)) : put(Mul, start, f.number(w.x.scale));
      if (!f.isnum(start) && w.x.c) v = put(Add, v, f.number(w.x.c));
      for (auto t : w.x.inv) v = put(Add, v, t.second == 1 ? t.first : put(Mul, t.first, f.number(t.second)));
      const Ref q = f.newtmp(cls), qn = f.newtmp(cls);
      Phi p;
      p.to = q, p.cls = cls;
      for (int32_t s : f.blk[h].pred) p.blk.push_back(s), p.arg.push_back(s == pre ? v : qn);
      f.blk[h].phi.push_back(std::move(p));
      f.tmp[q].blk = h, f.tmp[q].ins = -1;
      Ins i;
      i.op = Add, i.cls = i.acls = cls, i.a = q, i.b = f.number(mul(step, w.x.scale)), i.to = qn;
      i.loc = old.loc;
      steps.push_back(i);
      Ins &was = f.blk[w.blk].ins[(size_t)w.ins];   // (put may have moved the block's instructions: pre is not of the loop, but be sure)
      now.emplace_back(was.to, q);
      was = Ins();
      was.op = Nop;
    }
    // (read in its place everywhere: the instructions that made the old value have no reader left)
    auto fit = [&](Ref &r) {
      for (auto &t : now)
        if (r == t.first) r = t.second;
    };
    for (int32_t bi : f.order) {
      Blk &b = f.blk[bi];
      for (Phi &p : b.phi)
        for (Ref &r : p.arg) fit(r);
      for (Ins &i : b.ins) {
        if (i.op == Nop) continue;
        fit(i.a), fit(i.b);
        if (i.op == Select || i.op == Maskstore) fit(i.aux);
        if (i.op == Call) {
          fit(f.calls[i.aux].env);
          for (Arg &a : f.calls[i.aux].args) fit(a.r);
        }
      }
      fit(b.jarg);
    }
    // their steps, behind the count's own
    f.blk[f.tmp[next].blk].ins.insert(f.blk[f.tmp[next].blk].ins.begin() + f.tmp[next].ins + 1, steps.begin(), steps.end());
    any = true;
    count_uses(f);
    // what made the old values goes, where nothing else reads it
    for (bool more = true; more;) {
      more = false;
      for (size_t k = mine.size(); k-- > 0;) {
        std::vector<Ins> &v = f.blk[mine[k]].ins;
        for (size_t j = v.size(); j-- > 0;) {
          Ins &i = v[j];
          if (i.to <= 0 || f.tmp[i.to].nuse || !(i.op == Add || i.op == Sub || i.op == Neg || i.op == Copy || i.op == Mul || i.op == Shl)) continue;
          for (Ref r : {i.a, i.b})
            if (r > 0) f.tmp[r].nuse--;
          i = Ins();
          i.op = Nop;
          more = true;
        }
      }
    }
    for (int32_t bi : mine) {
      std::vector<Ins> &v = f.blk[bi].ins;
      v.erase(std::remove_if(v.begin(), v.end(), [](const Ins &i) { return i.op == Nop; }), v.end());
    }
    place(f);
    part.resize(f.tmp.size(), 0);
  }
  return any;
}

// Small branches that only choose values: both sides are computed, and conditional moves choose. As in QBE's ifopt.c, two
// instructions a side and two values at most. Returns whether there was one.
// moves: the machine has them; else only what becomes a comparison's value changes.
bool ifconvert(Fn &f, bool moves, bool mm) {
  auto side = [&](int32_t from, int32_t x, int32_t join) {   // does X do no more than that on its way to JOIN?
    if (x == join) return true;
    const Blk &b = f.blk[x];
    if (b.pred.size() != 1 || b.pred[0] != from || b.jt != Jjmp || b.s1 != join || !b.phi.empty() || b.pad >= 0 || b.eh >= 0) return false;
    int n = 0;
    for (const Ins &i : b.ins) switch (i.op) {
        case Nop: break;
        case Add: case Sub: case Neg: case Mul: case And: case Or: case Xor: case Sar: case Shr: case Shl: case Cmp: case Ext: case Exts:
        case Truncd: case Ftosi: case Ftoui: case Sitof: case Uitof: case Cast: case Copy: case Mulh:
          if (++n <= 2) break;
          return false;
        default: return false;
      }
    return true;
  };
  bool any = false;
  for (int32_t bi : f.order)
    for (;;) {
      Blk &b = f.blk[bi];
      if (b.rpo < 0 || b.jt != Jnz || b.s1 == b.s2 || b.eh >= 0 || b.jarg <= 0) break;
      int32_t x = b.s1, y = b.s2;
      int32_t j = f.blk[x].jt == Jjmp && f.blk[x].s1 == y ? y : f.blk[y].jt == Jjmp && f.blk[y].s1 == x ? x : f.blk[x].jt == Jjmp ? f.blk[x].s1 : -1;
      if (j < 0 || j == bi || j == 0 || f.blk[j].pred.size() != 2 || !side(bi, x, j) || !side(bi, y, j)) break;
      Blk &to = f.blk[j];
      bool ok = to.phi.size() <= 2;
      for (const Phi &p : to.phi) ok = ok && !isfp(p.cls);
      const Tmp &t = f.tmp[b.jarg];
      const Ins *d = t.ins >= 0 ? &f.blk[t.blk].ins[t.ins] : nullptr;
      if (d && (d->op != Cmp || d->to != b.jarg)) d = nullptr;
      if (d && d->cc >= CcFE) ok = false;   // (two flags)
      for (const Phi &p : to.phi)
        ok = ok && (moves || (f.isnum(p.arg[0]) && f.isnum(p.arg[1]) && (f.num(p.arg[0]) | f.num(p.arg[1])) == 1 && (f.num(p.arg[0]) & f.num(p.arg[1])) == 0 && !(d && isfp(d->acls))));
      // (x86-64: a < b ? a : b of floats is one instruction, with the same result for a NaN and for two zeros)
      uint8_t pick = 0;
      if (mm && !ok && d && isfp(d->acls) && (d->cc == CcA || d->cc == CcB) && to.phi.size() == 1 && to.phi[0].cls == d->acls && (x == j || f.blk[x].ins.empty()) && (y == j || f.blk[y].ins.empty())) {
        const Phi &p = to.phi[0];
        const size_t k = p.blk[0] == (x == j ? bi : x) ? 0 : 1;   // (the value where the condition holds)
        if (p.arg[k] == d->a && p.arg[1 - k] == d->b) pick = d->cc == CcB ? Fmin : Fmax;
        else if (p.arg[k] == d->b && p.arg[1 - k] == d->a) pick = d->cc == CcB ? Fmax : Fmin;
      }
      if (!ok && !pick) break;
      Ins cond;
      if (d) cond = *d;
      for (int32_t s : {x, y})
        if (s != j) b.ins.insert(b.ins.end(), f.blk[s].ins.begin(), f.blk[s].ins.end()), f.blk[s].ins.clear(), f.blk[s].rpo = -1;
      int32_t px = x == j ? bi : x;
      auto is_bool = [&](Ref r) -> bool {
        if (r <= 0 || f.tmp[r].cls != W) return false;
        const Tmp &tt = f.tmp[r];
        if (tt.ins >= 0) {
          const Ins &di = f.blk[tt.blk].ins[tt.ins];
          return di.op == Cmp || (di.op == And && f.isnum(di.b) && (uint32_t)f.num(di.b) <= 1);
        }
        for (const Phi &ph : f.blk[tt.blk].phi)
          if (ph.to == r) {
            for (Ref a : ph.arg)
              if (!(f.isnum(a) && (uint32_t)f.num(a) <= 1)) return false;
            return !ph.arg.empty();
          }
        return false;
      };
      for (const Phi &p : to.phi) {
        size_t k = p.blk[0] == px ? 0 : 1;
        Ins i;
        i.op = Select;
        i.cls = p.cls;
        i.to = p.to;
        i.a = p.arg[k];
        i.b = p.arg[1 - k];
        i.aux = b.jarg;
        i.loc = b.loc;
        if (pick) i.op = pick, i.acls = p.cls, i.aux = 0;
        else if (i.a == i.b) {
          i.op = Copy;
          i.b = 0;
          i.acls = i.cls;
          i.aux = 0;
        } else if (i.cls == W && ((i.a == b.jarg && f.isnum(i.b) && f.num(i.b) == 0) ||
                                (is_bool(b.jarg) && f.isnum(i.a) && f.num(i.a) == 1 && f.isnum(i.b) && f.num(i.b) == 0))) {
          i.op = Copy;
          i.a = b.jarg;
          i.b = 0;
          i.acls = W;
          i.aux = 0;
        } else if (f.isnum(i.a) && f.isnum(i.b) && (f.num(i.a) | f.num(i.b)) == 1 && (f.num(i.a) & f.num(i.b)) == 0 && !(d && isfp(cond.acls))) {
          bool no = f.num(i.a) == 0;   // 1 or 0: the condition itself
          i.op = Cmp;
          i.a = d ? cond.a : b.jarg;
          i.acls = d ? cond.acls : (uint8_t)W;
          i.cc = d ? cond.cc : (uint8_t)CcNE;
          i.b = d ? cond.b : f.number(0);
          i.aux = 0;
          if (no) i.cc = invert(i.cc);
        }
        b.ins.push_back(i);
      }
      // the join is the rest of the block
      std::vector<Ins> rest = std::move(to.ins);
      b.ins.insert(b.ins.end(), rest.begin(), rest.end());
      b.jt = to.jt, b.jarg = to.jarg, b.loc = to.loc, b.s1 = to.s1, b.s2 = to.s2, b.eh = to.eh;
      b.tab = std::move(to.tab);
      to = Blk();
      b.succs([&](int32_t s) {
        for (int32_t &q : f.blk[s].pred)
          if (q == j) q = bi;
        for (Phi &p : f.blk[s].phi)
          for (int32_t &q : p.blk)
            if (q == j) q = bi;
      });
      for (size_t k = 0; k < b.ins.size(); k++)
        if (Ref r = b.ins[k].to; r > 0 && b.ins[k].op != Nop) f.tmp[r].blk = bi, f.tmp[r].ins = (int32_t)k;
      any = true;
    }
  return any;
}

// Blocks that do the same and go on to the same places become one, whose phis choose what differed between them (the number
// that a call takes, the value that is stored); and so do the ends of two blocks, which are cut off them first: the cross-jumping
// of a C compiler. P: the class of an address. Returns whether one went.
// A block and the only one behind it, which nothing else jumps to, become one. Returns whether any did (repair is the caller's).
static bool join_runs(Fn &f) {
  bool joined = false;
  for (int32_t bi : f.order)
    for (;;) {
      Blk &b = f.blk[bi];
      if (b.rpo < 0 || b.jt != Jjmp || b.eh >= 0 || b.s1 == bi || b.s1 == 0) break;
      const int32_t si = b.s1;
      Blk &t = f.blk[si];
      if (t.pred.size() != 1 || !t.phi.empty() || t.pad >= 0 || t.cold != b.cold || t.wide != b.wide || t.zero != b.zero) break;
      b.ins.insert(b.ins.end(), t.ins.begin(), t.ins.end());
      b.jt = t.jt, b.jarg = t.jarg, b.loc = t.loc, b.s1 = t.s1, b.s2 = t.s2, b.eh = t.eh;
      b.tab = std::move(t.tab);
      t = Blk();
      b.succs([&](int32_t s2) {
        for (int32_t &q : f.blk[s2].pred)
          if (q == si) q = bi;
        for (Phi &p : f.blk[s2].phi)
          for (int32_t &q : p.blk)
            if (q == si) q = bi;
      });
      joined = true;
    }
  return joined;
}

bool merge(Fn &f, uint8_t P) {
  // a block and the only one behind it are one first: what is compared is whole runs
  const bool joined = join_runs(f);
  if (joined) repair(f);
  Opt cls(f, P);
  std::vector<char> out;                    // temporaries that another block than their own reads
  auto note = [&](Ref r, int32_t at) {
    if (r > 0 && f.tmp[r].blk != at) out[r] = 1;
  };
  auto reads = [&](int32_t bi) {
    const Blk &b = f.blk[bi];
    for (const Ins &i : b.ins) {
      if (i.op == Nop) continue;
      note(i.a, bi), note(i.b, bi);
      if (i.op == Select || i.op == Maskstore) note(i.aux, bi);
      if (i.op == Call) {
        const CallInfo &c = f.calls[i.aux];
        note(c.env, bi);
        for (const Arg &a : c.args) note(a.r, bi);
      }
    }
    note(b.jarg, bi);
  };
  struct Pair {
    Ref x, y;
    uint8_t cls;
  };
  std::vector<Pair> pairs;                  // what X reads from outside, or chooses, and what Y has there
  std::vector<std::pair<Ref, Ref>> made;    // what Y makes, and what X makes there
  std::vector<int32_t> xs, ys;              // their instructions
  auto list = [&](const Blk &b, std::vector<int32_t> &to) {
    to.clear();
    for (size_t k = 0; k < b.ins.size(); k++)
      if (b.ins[k].op != Nop) to.push_back((int32_t)k);
  };
  // Does Y, from its instruction J0 on, do what X does from I0 on? Fills pairs. Else *bad is how many instructions from the
  // start of those the first one is that differs (-1: what follows the instructions does).
  auto same = [&](int32_t xi, int32_t yi, size_t from, int *bad) {
    const Blk &x = f.blk[xi], &y = f.blk[yi];
    list(x, xs), list(y, ys);
    if (from > xs.size() || from > ys.size()) return *bad = -1, false;
    const size_t n = from, i0 = xs.size() - n, j0 = ys.size() - n;
    const int32_t xcut = n ? xs[i0] : (int32_t)x.ins.size(), ycut = n ? ys[j0] : (int32_t)y.ins.size();
    const bool whole = i0 == 0;             // X stays as it is, with its phis
    pairs.clear(), made.clear();
    bool ok = true;
    auto operand = [&](Ref a, Ref b, uint8_t c) {
      if (!ok || (a == 0 && b == 0)) return;
      if (a == 0 || b == 0) return void(ok = false);
      if (b > 0 && f.tmp[b].blk == yi && f.tmp[b].ins >= ycut) {
        for (const auto &m : made)
          if (m.first == b) return void(ok = ok && m.second == a);
        return void(ok = false);
      }
      if (a > 0 && f.tmp[a].blk == xi && f.tmp[a].ins >= xcut) return void(ok = false);
      if (a > 0 && b > 0 && f.tmp[a].cls != f.tmp[b].cls) return void(ok = false);
      if (a > 0) c = f.tmp[a].cls;
      else if (b > 0) c = f.tmp[b].cls;
      for (const Pair &p : pairs)
        if (p.x == a) return void(ok = ok && p.y == b && p.cls == c);
      if (pairs.size() >= 64) return void(ok = false);
      pairs.push_back({a, b, c});
    };
    *bad = -1;
    for (size_t k = 0; k < n; k++) {
      const Ins &p = x.ins[xs[i0 + k]], &q = y.ins[ys[j0 + k]];
      *bad = (int)k;
      if (p.op != q.op || p.cls != q.cls || p.cc != q.cc || p.acls != q.acls || p.size != q.size || p.sign != q.sign) return false;
      if (p.op == Alloc || p.op == Ehptr || p.op == Ehsel || p.op == Vastart) return false;
      if (p.op == Call && p.a != q.a && (p.a < 0 || q.a < 0)) return false;   // (no call of a function becomes one through a register)
      operand(p.a, q.a, cls.uclass(p, false));
      operand(p.b, q.b, cls.uclass(p, true));
      if (p.op == Call) {
        const CallInfo &c = f.calls[p.aux], &d = f.calls[q.aux];
        if (c.eh != d.eh || c.variadic != d.variadic || c.named != d.named || c.rettype != d.rettype || c.args.size() != d.args.size()) return false;
        operand(c.env, d.env, P);
        for (size_t k2 = 0; k2 < c.args.size(); k2++) {
          const Arg &a = c.args[k2], &b = d.args[k2];
          if (a.cls != b.cls || a.type != b.type || a.narrow != b.narrow || a.pair != b.pair) return false;
          operand(a.r, b.r, a.type >= 0 ? P : a.cls);
        }
      } else if (p.op == Select || p.op == Maskstore) {
        operand(p.aux, q.aux, p.op == Select ? (uint8_t)W : (uint8_t)X);
      } else if (p.aux != q.aux) {
        return false;
      }
      if ((p.to > 0) != (q.to > 0)) return false;
      if (q.to > 0) {
        if (out[q.to] || f.tmp[p.to].cls != f.tmp[q.to].cls) return false;
        made.push_back({q.to, p.to});
      }
      if (!ok) return false;
    }
    *bad = -1;
    operand(x.jarg, y.jarg, x.jt == Jret && f.rettype < 0 ? f.ret : (uint8_t)W);
    x.succs([&](int32_t s) {
      for (const Phi &p : f.blk[s].phi) {
        Ref a = 0, b = 0;
        for (size_t k = 0; k < p.blk.size(); k++) {
          if (p.blk[k] == xi) a = p.arg[k];
          if (p.blk[k] == yi) b = p.arg[k];
        }
        operand(a, b, p.cls);
      }
    });
    // (a phi of X that nothing here reads has no value on the ways into Y)
    if (whole)
      for (const Phi &p : x.phi) {
        bool has = false;
        for (const Pair &q : pairs) has = has || q.x == p.to;
        ok = ok && has;
      }
    return ok;
  };
  // the phis that it takes: one for each thing that differs
  auto phis = [&](int32_t xi, bool whole) {
    int np = 0;
    for (const Pair &p : pairs) np += p.x != p.y || (whole && p.x > 0 && f.tmp[p.x].blk == xi && f.tmp[p.x].ins < 0);
    return np;
  };
  auto fits = [&](const Blk &b, int32_t bi) {
    return b.rpo >= 0 && bi != 0 && b.eh < 0 && b.pad < 0 && (b.jt == Jjmp || b.jt == Jnz || b.jt == Jret || b.jt == Jhlt) && b.s1 != bi && b.s2 != bi;
  };
  // The last N instructions of block BI and its jump become a block of their own, which it jumps to. Returns that block.
  auto split = [&](int32_t bi, size_t n) {
    const int32_t ti = (int32_t)f.blk.size();
    f.blk.emplace_back();
    Blk &b = f.blk[bi], &t = f.blk[ti];
    list(b, xs);
    const int32_t at = xs[xs.size() - n];
    t.ins.assign(b.ins.begin() + at, b.ins.end());
    b.ins.resize((size_t)at);
    t.jt = b.jt, t.jarg = b.jarg, t.loc = b.loc, t.s1 = b.s1, t.s2 = b.s2;
    t.rpo = b.rpo, t.depth = b.depth, t.loop = b.loop, t.cold = b.cold, t.wide = b.wide, t.idom = bi;
    t.pred = {bi};
    b.jt = Jjmp, b.jarg = 0, b.s1 = ti, b.s2 = -1;
    t.succs([&](int32_t s) {
      for (int32_t &q : f.blk[s].pred)
        if (q == bi) q = ti;
      for (Phi &p : f.blk[s].phi)
        for (int32_t &q : p.blk)
          if (q == bi) q = ti;
    });
    for (size_t k = 0; k < t.ins.size(); k++)
      if (Ref r = t.ins[k].to; r > 0 && t.ins[k].op != Nop) f.tmp[r].blk = ti, f.tmp[r].ins = (int32_t)k;
    reads(ti);
    return ti;
  };
  // Y, which does what X does (pairs), goes: what came to it comes to X.
  auto fold = [&](int32_t xi, int32_t yi) {
    Blk &x = f.blk[xi], &yb = f.blk[yi];
    for (const Pair &p : pairs) {
      const bool phi = p.x > 0 && f.tmp[p.x].blk == xi && f.tmp[p.x].ins < 0;
      if (p.x == p.y && !phi) continue;
      if (!phi) {
        Phi h;
        h.cls = p.cls;
        h.to = f.newtmp(p.cls);
        f.tmp[h.to].blk = xi, f.tmp[h.to].ins = -1;
        out.push_back(0);
        h.blk = x.pred;
        h.arg.assign(x.pred.size(), p.x);
        // X reads the phi where it read that
        auto put = [&](Ref &r) {
          if (r == p.x) r = h.to;
        };
        for (Ins &i : x.ins) {
          if (i.op == Nop) continue;
          put(i.a), put(i.b);
          if (i.op == Select || i.op == Maskstore) put(i.aux);
          if (i.op == Call) {
            CallInfo &c = f.calls[i.aux];
            put(c.env);
            for (Arg &a : c.args) put(a.r);
          }
        }
        put(x.jarg);
        x.succs([&](int32_t s) {
          for (Phi &q : f.blk[s].phi)
            for (size_t k2 = 0; k2 < q.blk.size(); k2++)
              if (q.blk[k2] == xi) put(q.arg[k2]);
        });
        for (int32_t q : yb.pred) h.blk.push_back(q), h.arg.push_back(p.y);
        note(p.x, xi), note(p.y, xi);
        x.phi.push_back(h);
      } else {
        for (Phi &h : x.phi)
          if (h.to == p.x)
            for (int32_t q : yb.pred) h.blk.push_back(q), h.arg.push_back(p.y);
        note(p.y, xi);
      }
    }
    for (int32_t q : yb.pred) {
      Blk &pb = f.blk[q];
      if (pb.s1 == yi) pb.s1 = xi;
      if (pb.s2 == yi) pb.s2 = xi;
      for (int32_t &t : pb.tab)
        if (t == yi) t = xi;
      if (std::find(x.pred.begin(), x.pred.end(), q) == x.pred.end()) x.pred.push_back(q);
    }
    yb.succs([&](int32_t s) {
      Blk &sb = f.blk[s];
      for (Phi &q : sb.phi)
        for (size_t k2 = 0; k2 < q.blk.size(); k2++)
          if (q.blk[k2] == yi) {
            q.blk.erase(q.blk.begin() + (long)k2), q.arg.erase(q.arg.begin() + (long)k2);
            break;
          }
      sb.pred.erase(std::remove(sb.pred.begin(), sb.pred.end(), yi), sb.pred.end());
    });
    yb = Blk();
  };
  bool any = false;
  for (int round = 0; round < 6; round++) {
    if (round) repair(f);
    place(f);
    out.assign(f.tmp.size(), 0);
    for (int32_t bi : f.order) {
      for (const Phi &p : f.blk[bi].phi)
        for (size_t k = 0; k < p.arg.size(); k++) note(p.arg[k], p.blk[k]);
      reads(bi);
    }
    bool went = false;
    std::unordered_map<uint64_t, std::vector<int32_t>> kinds, lasts;
    const std::vector<int32_t> order = f.order;
    for (size_t n = order.size(); n-- > 0;) {
      const int32_t yi = order[n];
      if (!fits(f.blk[yi], yi)) continue;
      list(f.blk[yi], ys);
      const int ny = (int)ys.size();
      const uint64_t to = f.blk[yi].jt * 31 + (uint64_t)(f.blk[yi].s1 + 1) * 0x9E3779B97F4A7C15ull + (uint64_t)(f.blk[yi].s2 + 1) * 0xff51afd7ed558ccdull;
      uint64_t key = to, last = to;
      for (int32_t k : ys) {
        const Ins &i = f.blk[yi].ins[k];
        key = key * 1099511628211ull + i.op + ((uint64_t)i.cls << 8) + ((uint64_t)i.size << 16);
      }
      for (int k = ny; k-- > 0 && k >= ny - 2;) {
        const Ins &i = f.blk[yi].ins[ys[k]];
        last = last * 1099511628211ull + i.op + ((uint64_t)i.cls << 8) + ((uint64_t)i.size << 16);
      }
      bool merged = false;
      int bad;
      {
        std::vector<int32_t> &ks = kinds[key];
        for (size_t k = 0; k < ks.size() && k < 8 && !merged && f.blk[yi].phi.empty(); k++) {
          const int32_t xi = ks[k];
          if (!fits(f.blk[xi], xi) || !same(xi, yi, (size_t)ny, &bad)) continue;
          const Blk &x = f.blk[xi], &y = f.blk[yi];
          const int np = phis(xi, true);
          if (np && ny <= 2 * np) continue;   // (blocks with nothing in them that go to one place are one too)
          bool apart = true;
          for (int32_t q : y.pred) apart = apart && q != xi && q != yi && (np == 0 || std::find(x.pred.begin(), x.pred.end(), q) == x.pred.end());
          for (int32_t q : x.pred) apart = apart && q != xi && q != yi;
          if (!apart) continue;
          fold(xi, yi);
          merged = went = any = true;
        }
        if (!merged) ks.push_back(yi);
      }
      if (merged || ny < 3) continue;
      // the end of it and of another
      std::vector<int32_t> &ls = lasts[last];
      for (size_t k = 0; k < ls.size() && k < 8 && !merged; k++) {
        int32_t xi = ls[k];
        if (xi == yi || !fits(f.blk[xi], xi) || f.blk[xi].cold != f.blk[yi].cold || f.blk[xi].wide != f.blk[yi].wide) continue;
        if (f.blk[xi].jt != f.blk[yi].jt || f.blk[xi].s1 != f.blk[yi].s1 || f.blk[xi].s2 != f.blk[yi].s2) continue;
        list(f.blk[xi], xs);
        const size_t nx = xs.size();
        size_t len = std::min(nx, (size_t)ny);
        if (len == (size_t)ny) len = (size_t)ny - 1;   // (all of Y: that was tried, or Y has phis)
        // (the longest one that is longer than its phis: measured on a program of 3 MB, where a stricter bound left more code)
        bool found = false;
        for (int tries = 0; tries < 10 && len >= 3; tries++) {
          if (!same(xi, yi, len, &bad)) {
            if (bad < 0) break;
            len -= (size_t)bad + 1;
          } else if ((int)len <= phis(xi, len == nx)) {
            len--;
          } else {
            found = true;
            break;
          }
        }
        if (!found) continue;
        const bool whole = len == nx;
        if (whole) {
          bool apart = true;
          for (int32_t q : f.blk[xi].pred) apart = apart && q != xi && q != yi;
          if (!apart) continue;
        }
        const int32_t ti = whole ? xi : split(xi, len);
        const int32_t ui = split(yi, len);
        if (same(ti, ui, len, &bad)) fold(ti, ui);
        if (!whole) ls[k] = ti;               // (what the next one is compared with)
        merged = went = any = true;
      }
      if (!merged) ls.push_back(yi);
    }
    if (!went) break;
  }
  if (any) repair(f), place(f);
  return any || joined;
}

void prune_edges(Fn &f) {
  for (size_t bi = 0; bi < f.blk.size(); bi++) {
    Blk &b = f.blk[bi];
    if (b.rpo < 0) continue;
    for (Phi &p : b.phi) {
      size_t k = 0;
      for (size_t i = 0; i < p.blk.size(); i++) {
        bool edge = false;
        f.blk[p.blk[i]].succs([&](int32_t s) { edge = edge || s == (int32_t)bi; });
        if (!edge) continue;
        p.blk[k] = p.blk[i];
        p.arg[k++] = p.arg[i];
      }
      p.blk.resize(k);
      p.arg.resize(k);
    }
  }
}

}  // namespace

// The null checks that the processor makes (-N; the nullck of our QBE): `if (p == 0) pathb_check(1, 5)` goes when each way
// on from it comes to a load whose value is needed, or to a store, at p + less than a page, or to the end of the program in another failed
// check, before anything that is seen from outside. It is the last change of the code, so that no access leaves its place behind it.
struct NullChecks {
  Module &m;
  Fn &f;
  std::vector<char> live;   // values that something with an effect is made of
  static constexpr int64_t Page = 4096;

  const Ins *def(Ref r) const { return r > 0 && f.tmp[r].ins >= 0 ? &f.blk[f.tmp[r].blk].ins[f.tmp[r].ins] : nullptr; }
  void mark() {
    live.assign(f.tmp.size(), 0);
    std::vector<Ref> todo;
    std::vector<const Phi *> phis(f.tmp.size(), nullptr);
    auto u = [&](Ref r) {
      if (r > 0 && !live[r]) live[r] = 1, todo.push_back(r);
    };
    auto args = [&](const Ins &i) {
      u(i.a), u(i.b);
      if (i.op == Select || i.op == Maskstore) u(i.aux);
    };
    for (int32_t b : f.order) {
      for (const Phi &p : f.blk[b].phi) phis[p.to] = &p;
      for (const Ins &i : f.blk[b].ins) switch (i.op) {
          case Call:
            u(f.calls[i.aux].env);
            for (const Arg &a : f.calls[i.aux].args) u(a.r);
            [[fallthrough]];
          case Store: case Maskstore: case Vload: case Blit: case Xadd: case Cmpxchg0: case Cmpxchg1: case Vastart: args(i);
        }
      u(f.blk[b].jarg);
    }
    while (!todo.empty()) {
      Ref r = todo.back();
      todo.pop_back();
      if (const Phi *p = phis[r])
        for (Ref a : p->arg) u(a);
      else if (const Ins *d = def(r))
        args(*d);
    }
  }
  Ref root(Ref r, int64_t *off) const {   // what R is a constant offset from
    *off = 0;
    for (int n = 0; n < 8; n++) {
      const Ins *d = def(r);
      if (!d || d->cls != L || d->a <= 0 || f.tmp[d->a].cls != L) break;
      if (d->op == Copy) {
        r = d->a;
        continue;
      }
      if (d->op != Add || !f.isnum(d->b) || f.num(d->b) < -(1 << 30) || f.num(d->b) > 1 << 30) break;
      *off += f.num(d->b);
      r = d->a;
    }
    return r;
  }
  bool trap(int32_t b) const {   // it only reports a failed check
    const Blk &k = f.blk[b];
    bool call = false;
    if (k.jt != Jhlt || !k.phi.empty()) return false;
    for (const Ins &i : k.ins) {
      if (i.op == Nop) continue;
      if (i.op != Call || i.a >= 0 || f.con[~i.a].sym < 0 || m.syms[f.con[~i.a].sym] != "pathb_check") return false;
      call = true;
    }
    return call;
  }
  bool faults(int32_t b, Ref p, int64_t off, int depth) const {
    if (trap(b)) return true;
    const Blk &k = f.blk[b];
    auto at = [&](Ref r, int64_t n) {
      int64_t o;
      return root(r, &o) == p && o >= off && o - off + n <= Page;
    };
    for (const Ins &i : k.ins) switch (i.op) {
        case Load:
          if (i.to > 0 && live[i.to] && at(i.a, 1)) return true;
          break;
        case Vload:
          if (at(i.a, 1)) return true;
          break;
        case Store:
          if (at(i.b, 1)) return true;
          break;
        case Blit:
          if (i.aux > 0 && (at(i.a, i.aux) || at(i.b, i.aux))) return true;
          break;
        case Call: case Xadd: case Cmpxchg0: case Cmpxchg1: case Vastart: case Ehptr: case Ehsel: case Alloc: case Div: case Rem: case Udiv: case Urem: return false;
      }
    if (!depth || k.eh >= 0) return false;
    if (k.jt == Jjmp) return faults(k.s1, p, off, depth - 1);
    return k.jt == Jnz && faults(k.s1, p, off, depth - 1) && faults(k.s2, p, off, depth - 1);
  }
  bool run() {
    bool any = false;
    for (int32_t bi : f.order) {
      Blk &b = f.blk[bi];
      const Ins *c = b.jt == Jnz && b.s1 != b.s2 && b.eh < 0 ? def(b.jarg) : nullptr;
      if (!c || c->op != Cmp || (c->cc != CcE && c->cc != CcNE) || c->acls != L || c->a <= 0 || !f.isnum(c->b) || f.num(c->b)) continue;
      int32_t to = c->cc == CcE ? b.s1 : b.s2, on = c->cc == CcE ? b.s2 : b.s1;
      if (!trap(to)) continue;
      int64_t off;
      Ref p = root(c->a, &off);
      if (live.empty()) mark();
      if (!faults(on, p, off, 8)) continue;
      b.jt = Jjmp;
      b.jarg = 0;
      b.s1 = on;
      b.s2 = -1;
      any = true;
    }
    return any;
  }
};

// The allocs that nothing uses: their loads became values and their stores went (unread). They would take room in the frame, thousands of
// words of it where the IL keeps each temporary in memory, as mrbbc's does.
void unused(Fn &f) {
  for (size_t k = f.order.size(); k-- > 0;) {
    std::vector<Ins> &v = f.blk[f.order[k]].ins;
    for (size_t j = v.size(); j-- > 0;) {
      Ins &i = v[j];
      if ((i.op != Alloc && i.op != Add && i.op != Copy) || f.tmp[i.to].nuse) continue;
      for (Ref r : {i.a, i.b})
        if (r > 0) f.tmp[r].nuse--;
      i.op = Nop;
    }
  }
}

// Target-aware register-pressure and speed/size cost model for loop passes.
// Estimates live integer registers (header phis + loop-invariant uses + scratch)
// against the target's allocatable GPR budget so hoisting and IVSR never induce
// spills in register-heavy loops and never bloat cold blocks.
static int gpr_budget(const Options &opt) {
  if (opt.ia32) return 5;
  if (opt.csky || opt.mips) return 10;
  if (opt.arch == A64 || opt.arch == R64) return 24;
  return 13;   // x86-64: 14 allocatable GPRs minus 1 scratch headroom
}

static int loop_gpr_headroom(const Fn &f, const Options &opt, int32_t h,
                             const std::vector<int32_t> &body,
                             const std::vector<int32_t> &mark) {
  auto inloop = [&](int32_t b) { return b >= 0 && mark[b] == h; };
  int live = 2;   // baseline intra-block scratch temps
  for (const Phi &p : f.blk[h].phi)
    if (!isfp(p.cls)) live++;
  std::vector<char> seen(f.tmp.size(), 0);
  auto count_inv = [&](Ref r) {
    if (r <= 0 || seen[r]) return;
    if (isfp(f.tmp[r].cls)) return;
    if (!inloop(f.tmp[r].blk)) {
      seen[r] = 1;
      live++;
    }
  };
  for (int32_t bi : body) {
    const Blk &bb = f.blk[bi];
    for (const Phi &p : bb.phi)
      for (Ref a : p.arg) count_inv(a);
    for (const Ins &i : bb.ins) {
      if (i.op == Nop) continue;
      count_inv(i.a);
      count_inv(i.b);
      if (i.op == Select || i.op == Maskstore) count_inv(i.aux);
    }
    if (bb.jt == Jnz || bb.jt == Jret || bb.jt == Jtab) count_inv(bb.jarg);
  }
  int budget = gpr_budget(opt);
  return live < budget ? budget - live : 0;
}

// Hoist loop-invariant Loads from the header of a write-free loop into its
// single unconditional preheader. Only header loads are moved, so a 0-trip loop
// never executes a load it would not already have executed.
static bool hoist_loads(Fn &f, const Options &opt) {
  auto dom = [&](int32_t a, int32_t b) { return f.blk[a].dpre <= f.blk[b].dpre && f.blk[b].dpre < f.blk[a].dpost; };
  std::vector<int32_t> mark(f.blk.size(), -1), work, body;
  bool any = false;
  for (size_t oi = f.order.size(); oi-- > 0;) {
    int32_t h = f.order[oi];
    Blk &hb = f.blk[h];
    if (hb.loop != h || hb.wide || hb.cold || hb.eh >= 0) continue;
    int32_t pre = -1, npre = 0;
    work.clear();
    for (int32_t p : hb.pred) {
      if (dom(h, p)) work.push_back(p);
      else pre = p, npre++;
    }
    if (work.empty() || npre != 1 || f.blk[pre].jt != Jjmp || f.blk[pre].s1 != h || f.blk[pre].eh >= 0) continue;
    body.clear();
    mark[h] = h;
    body.push_back(h);
    while (!work.empty()) {
      int32_t b = work.back();
      work.pop_back();
      if (mark[b] == h) continue;
      mark[b] = h;
      body.push_back(b);
      for (int32_t p : f.blk[b].pred) work.push_back(p);
    }
    auto inloop = [&](int32_t b) { return b >= 0 && mark[b] == h; };
    bool writes = false;
    for (int32_t b : body) {
      for (const Ins &i : f.blk[b].ins) {
        switch (i.op) {
          case Store: case Blit: case Call: case Xadd: case Cmpxchg0: case Cmpxchg1:
          case Maskstore: case Vload: case Vastart: case Alloc:
            writes = true;
            break;
          default: break;
        }
        if (writes) break;
      }
      if (writes) break;
    }
    if (writes) continue;
    int headroom = loop_gpr_headroom(f, opt, h, body, mark);
    for (Ins &i : hb.ins) {
      if (i.op != Load) continue;
      if (i.a > 0 && inloop(f.tmp[i.a].blk)) continue;
      if (!isfp(i.cls)) {
        if (headroom <= 0) continue;
        headroom--;
      }
      f.blk[pre].ins.push_back(i);
      f.tmp[i.to].blk = pre;
      i.op = Nop;
      any = true;
    }
  }
  return any;
}

// Induction variable strength reduction + end-pointer comparison for counted
// loops `for (int i = 0; i < n; i++)` on 64-bit targets. Turns repeated
// `base + extsw(i) * sc` into a pointer phi `p += sc` and replaces `i < n`
// with `p != base + max(n, 0) * sc` when `i` has no other uses.
static bool ivsr(Fn &f, const Options &opt) {
  if (opt.words()) return false;
  count_uses(f);
  auto dom = [&](int32_t a, int32_t b) { return f.blk[a].dpre <= f.blk[b].dpre && f.blk[b].dpre < f.blk[a].dpost; };
  std::vector<int32_t> mark(f.blk.size(), -1), work, body;
  bool any = false;

  for (size_t oi = f.order.size(); oi-- > 0;) {
    int32_t h = f.order[oi];
    Blk &hb = f.blk[h];
    if (hb.loop != h || hb.wide || hb.cold || hb.eh >= 0 || hb.jt != Jnz) continue;

    int32_t pre = -1, npre = 0, latch = -1, nlatch = 0;
    for (int32_t p : hb.pred) {
      if (dom(h, p)) latch = p, nlatch++;
      else pre = p, npre++;
    }
    if (npre != 1 || nlatch != 1 || latch == h) continue;
    if (f.blk[pre].jt != Jjmp || f.blk[pre].s1 != h || f.blk[pre].eh >= 0) continue;
    if (f.blk[latch].jt != Jjmp || f.blk[latch].s1 != h || f.blk[latch].eh >= 0) continue;

    // Collect natural loop body
    body.clear();
    mark[h] = h;
    body.push_back(h);
    work.clear();
    work.push_back(latch);
    while (!work.empty()) {
      int32_t b = work.back();
      work.pop_back();
      if (mark[b] == h) continue;
      mark[b] = h;
      body.push_back(b);
      for (int32_t p : f.blk[b].pred) work.push_back(p);
    }
    auto inloop = [&](int32_t b) { return b >= 0 && mark[b] == h; };

    bool hascall = false;
    for (int32_t b : body)
      for (const Ins &i : f.blk[b].ins)
        if (i.op == Call) { hascall = true; break; }
    if (hascall) continue;

    // Find header Cmp(CcL, W, iv, bound) feeding hb.jarg
    int hcmp_idx = -1;
    for (size_t j = 0; j < hb.ins.size(); j++)
      if (hb.ins[j].op == Cmp && hb.ins[j].to == hb.jarg && hb.ins[j].cc == CcL && hb.ins[j].acls == W && f.tmp[hb.ins[j].to].nuse == 1) {
        hcmp_idx = (int)j;
        break;
      }
    if (hcmp_idx < 0 || hb.ins[hcmp_idx].a <= 0) continue;
    Ref iv = hb.ins[hcmp_idx].a, bound = hb.ins[hcmp_idx].b;
    if (bound > 0 && inloop(f.tmp[bound].blk)) continue;

    // Verify iv is a header phi: iv = phi(pre: 0, latch: iv_next) with iv_next = Add(iv, 1)
    int iv_phi_idx = -1;
    Ref iv_next = 0;
    for (size_t pi = 0; pi < hb.phi.size(); pi++) {
      const Phi &p = hb.phi[pi];
      if (p.to != iv || p.cls != W || p.blk.size() != 2) continue;
      Ref init = 0, lat = 0;
      for (size_t a = 0; a < 2; a++) {
        if (p.blk[a] == pre) init = p.arg[a];
        else if (p.blk[a] == latch) lat = p.arg[a];
      }
      if (init < 0 && f.isnum(init) && f.num(init) == 0 && lat > 0) {
        iv_phi_idx = (int)pi;
        iv_next = lat;
      }
      break;
    }
    if (iv_phi_idx < 0) continue;
    int32_t inc_blk = f.tmp[iv_next].blk, inc_idx = f.tmp[iv_next].ins;
    if (!inloop(inc_blk) || inc_idx < 0 || !dom(inc_blk, latch)) continue;
    const Ins &inc_chk = f.blk[inc_blk].ins[inc_idx];
    if (inc_chk.op != Add || inc_chk.cls != W) continue;
    if (!((inc_chk.a == iv && f.isnum(inc_chk.b) && f.num(inc_chk.b) == 1) ||
          (inc_chk.b == iv && f.isnum(inc_chk.a) && f.num(inc_chk.a) == 1))) continue;

    // Helper: check whether Ref r is used outside the loop
    auto used_outside = [&](Ref r) {
      for (int32_t bi : f.order) {
        if (inloop(bi)) continue;
        const Blk &bb = f.blk[bi];
        for (const Phi &p : bb.phi)
          for (Ref a : p.arg)
            if (a == r) return true;
        for (const Ins &i : bb.ins) {
          if (i.op == Nop) continue;
          if (i.a == r || i.b == r || ((i.op == Select || i.op == Maskstore) && i.aux == r)) return true;
          if (i.op == Call) {
            const CallInfo &ci = f.calls[i.aux];
            if (ci.env == r) return true;
            for (const Arg &ca : ci.args)
              if (ca.r == r) return true;
          }
        }
        if ((bb.jt == Jnz || bb.jt == Jret || bb.jt == Jtab) && bb.jarg == r) return true;
      }
      return false;
    };

    // Match address expressions `Add(base, scale(extsw(iv)))` inside the loop
    auto match_scaled_iv = [&](Ref r, int64_t &sc) -> bool {
      if (r <= 0 || !inloop(f.tmp[r].blk) || f.tmp[r].ins < 0) return false;
      const Ins &d = f.blk[f.tmp[r].blk].ins[f.tmp[r].ins];
      if (d.op == Ext && d.cls == L && d.size == 4 && d.sign && d.a == iv) {
        sc = 1;
        return true;
      }
      if ((d.op == Shl || d.op == Mul) && d.cls == L && d.a > 0 && f.isnum(d.b) && inloop(f.tmp[d.a].blk) && f.tmp[d.a].ins >= 0) {
        const Ins &e = f.blk[f.tmp[d.a].blk].ins[f.tmp[d.a].ins];
        if (e.op == Ext && e.cls == L && e.size == 4 && e.sign && e.a == iv) {
          int64_t v = f.num(d.b);
          if (d.op == Shl && v >= 0 && v <= 8) { sc = 1LL << v; return true; }
          if (d.op == Mul && v > 0 && v <= 256) { sc = v; return true; }
        }
      }
      return false;
    };

    struct Cand {
      int32_t blk;
      size_t idx;
      Ref base;
      int64_t sc;
      Ref to;
    };
    std::vector<Cand> cands;
    for (int32_t bi : body) {
      Blk &bb = f.blk[bi];
      for (size_t j = 0; j < bb.ins.size(); j++) {
        const Ins &i = bb.ins[j];
        if (i.op != Add || i.cls != L || used_outside(i.to)) continue;
        int64_t sc = 0;
        Ref base = 0;
        if (match_scaled_iv(i.b, sc) && i.a > 0 && !inloop(f.tmp[i.a].blk)) base = i.a;
        else if (match_scaled_iv(i.a, sc) && i.b > 0 && !inloop(f.tmp[i.b].blk)) base = i.b;
        else continue;
        cands.push_back({bi, j, base, sc, i.to});
      }
    }
    if (cands.empty()) continue;

    // Prioritize scaled groups (sc > 1 saves ~2 insns/iter vs ~1 for sc == 1)
    // and cap total groups to available GPR headroom (+1 because iv/base are freed).
    int headroom = loop_gpr_headroom(f, opt, h, body, mark) + 1;
    int max_groups = std::min(4, std::max(1, headroom));
    std::stable_sort(cands.begin(), cands.end(), [](const Cand &x, const Cand &y) {
      return (x.sc > 1) > (y.sc > 1);
    });

    // Group by (base, sc), bounded by max_groups
    struct Group {
      Ref base;
      int64_t sc;
      Ref pv, pnext;
    };
    std::vector<Group> groups;
    for (const Cand &c : cands) {
      int gi = -1;
      for (size_t g = 0; g < groups.size(); g++)
        if (groups[g].base == c.base && groups[g].sc == c.sc) { gi = (int)g; break; }
      if (gi < 0) {
        if ((int)groups.size() >= max_groups) continue;
        Ref pv = f.newtmp(L), pnext = f.newtmp(L);
        gi = (int)groups.size();
        groups.push_back({c.base, c.sc, pv, pnext});
      }
      // Replace all uses of c.to in the loop with groups[gi].pv
      Ref oldr = c.to, newr = groups[gi].pv;
      for (int32_t bi : body) {
        Blk &bb = f.blk[bi];
        for (Phi &p : bb.phi)
          for (Ref &a : p.arg)
            if (a == oldr) a = newr;
        for (Ins &i : bb.ins) {
          if (i.op == Nop) continue;
          if (i.a == oldr) i.a = newr;
          if (i.b == oldr) i.b = newr;
          if ((i.op == Select || i.op == Maskstore) && i.aux == oldr) i.aux = newr;
        }
        if ((bb.jt == Jnz || bb.jt == Jret || bb.jt == Jtab) && bb.jarg == oldr) bb.jarg = newr;
      }
      f.blk[c.blk].ins[c.idx].op = Nop;
    }
    if (groups.empty()) continue;

    // Emit pointer phis in h and increments in latch
    for (const Group &g : groups) {
      Phi np;
      np.to = g.pv;
      np.cls = L;
      np.blk = {pre, latch};
      np.arg = {g.base, g.pnext};
      f.blk[h].phi.push_back(std::move(np));
      Ins step;
      step.op = Add;
      step.cls = L;
      step.to = g.pnext;
      step.a = g.pv;
      step.b = f.number(g.sc);
      f.blk[latch].ins.push_back(step);
    }

    // Clean dead pure instructions in the loop so iv's use count is exact
    auto used_anywhere = [&](Ref r) {
      for (int32_t bi : f.order) {
        const Blk &bb = f.blk[bi];
        for (const Phi &p : bb.phi)
          for (Ref a : p.arg)
            if (a == r) return true;
        for (const Ins &i : bb.ins) {
          if (i.op == Nop) continue;
          if (i.a == r || i.b == r || ((i.op == Select || i.op == Maskstore) && i.aux == r)) return true;
          if (i.op == Call) {
            const CallInfo &ci = f.calls[i.aux];
            if (ci.env == r) return true;
            for (const Arg &ca : ci.args)
              if (ca.r == r) return true;
          }
        }
        if ((bb.jt == Jnz || bb.jt == Jret || bb.jt == Jtab) && bb.jarg == r) return true;
      }
      return false;
    };
    bool dce;
    do {
      dce = false;
      for (int32_t bi : body) {
        for (Ins &i : f.blk[bi].ins) {
          if (i.op == Ext || i.op == Shl || i.op == Mul || i.op == Add) {
            if (i.to > 0 && !used_anywhere(i.to)) {
              i.op = Nop;
              dce = true;
            }
          }
        }
      }
    } while (dce);

    // End-pointer comparison: if iv is only used by hcmp and inc_ins, and iv_next
    // is only used by hb.phi[iv_phi_idx], replace `iv < bound` with `pv < end`.
    auto count_ref = [&](Ref r) {
      int n = 0;
      for (int32_t bi : f.order) {
        const Blk &bb = f.blk[bi];
        for (const Phi &p : bb.phi)
          for (Ref a : p.arg)
            if (a == r) n++;
        for (const Ins &i : bb.ins) {
          if (i.op == Nop) continue;
          if (i.a == r) n++;
          if (i.b == r) n++;
          if ((i.op == Select || i.op == Maskstore) && i.aux == r) n++;
          if (i.op == Call) {
            const CallInfo &ci = f.calls[i.aux];
            if (ci.env == r) n++;
            for (const Arg &ca : ci.args)
              if (ca.r == r) n++;
          }
        }
        if ((bb.jt == Jnz || bb.jt == Jret || bb.jt == Jtab) && bb.jarg == r) n++;
      }
      return n;
    };

    if (count_ref(iv) == 2 && count_ref(iv_next) == 1) {
      const Group &g = groups[0];
      Ref end = 0;
      if (bound < 0 && f.isnum(bound)) {
        int64_t N = f.num(bound);
        if (N >= 0 && N <= INT32_MAX && profitable(opt, {3, 4, f.blk[h].depth})) {
          end = f.newtmp(L);
          Ins e;
          e.op = Add; e.cls = L; e.to = end; e.a = g.base; e.b = f.number(N * g.sc);
          f.blk[pre].ins.push_back(e);
        }
      } else if (bound > 0 && f.tmp[bound].cls == W && opt.arch != R64 && profitable(opt, {3, 20, f.blk[h].depth})) {
        Ref pos = f.newtmp(W), nc = f.newtmp(W), n64 = f.newtmp(L);
        Ins c0, s0, ex0, ad0;
        c0.op = Cmp; c0.cls = W; c0.acls = W; c0.cc = CcG; c0.to = pos; c0.a = bound; c0.b = f.number(0);
        s0.op = Select; s0.cls = W; s0.to = nc; s0.a = bound; s0.b = f.number(0); s0.aux = pos;
        ex0.op = Ext; ex0.cls = L; ex0.size = 4; ex0.sign = true; ex0.to = n64; ex0.a = nc;
        f.blk[pre].ins.push_back(c0);
        f.blk[pre].ins.push_back(s0);
        f.blk[pre].ins.push_back(ex0);
        Ref off = n64;
        if (g.sc > 1) {
          off = f.newtmp(L);
          Ins sc0;
          sc0.cls = L; sc0.to = off; sc0.a = n64;
          if ((g.sc & (g.sc - 1)) == 0) {
            int sh = 0;
            while ((1LL << sh) < g.sc) sh++;
            sc0.op = Shl; sc0.b = f.number(sh);
          } else {
            sc0.op = Mul; sc0.b = f.number(g.sc);
          }
          f.blk[pre].ins.push_back(sc0);
        }
        end = f.newtmp(L);
        ad0.op = Add; ad0.cls = L; ad0.to = end; ad0.a = g.base; ad0.b = off;
        f.blk[pre].ins.push_back(ad0);
      }
      if (end) {
        Ins &hc = f.blk[h].ins[hcmp_idx];
        hc.cc = CcNE;   // (the base may be any number: base + i * sc may pass 0 on its way to the end, but it meets the end exactly)
        hc.acls = L;
        hc.a = g.pv;
        hc.b = end;
        f.blk[inc_blk].ins[inc_idx].op = Nop;
        f.blk[h].phi.erase(f.blk[h].phi.begin() + iv_phi_idx);
      }
    }
    any = true;
    count_uses(f);
    place(f);   // (the loops around ask where the new values are made)
  }
  return any;
}

// 4x scalar unrolling for small innermost countable pointer-end loops (such as
// IEEE-754 float reductions that cannot be reassociated by the vectorizer).
// Preserves exact sequential iteration order and is gated by PassCost.
static bool unroll(Fn &f, const Options &opt) {
  if (opt.words() || opt.code16 || opt.optsize || opt.unroll == 0) return false;
  auto dom = [&](int32_t a, int32_t b) { return f.blk[a].dpre <= f.blk[b].dpre && f.blk[b].dpre < f.blk[a].dpost; };
  bool any = false;
  std::vector<int32_t> order = f.order;
  for (size_t oi = order.size(); oi-- > 0;) {
    int32_t h = order[oi];
    if (f.blk[h].loop != h || f.blk[h].wide || f.blk[h].cold || f.blk[h].eh >= 0 || f.blk[h].pad >= 0 || f.blk[h].jt != Jnz) continue;
    if (f.blk[h].pred.size() != 2) continue;
    int32_t pre = -1, latch = -1;
    for (int32_t p : f.blk[h].pred) {
      if (dom(h, p)) latch = p;
      else pre = p;
    }
    if (pre < 0 || latch < 0 || latch == h) continue;
    if (f.blk[pre].jt != Jjmp || f.blk[pre].s1 != h || f.blk[pre].eh >= 0) continue;

    // Header: the loop-exit comparison feeding jarg, plus pure pass-throughs (Copy/Ext)
    // feeding it (e.g. extsw of a w counter against an l bound). The pass-throughs are
    // re-emitted per unrolled copy below, so the body may use them.
    int hcmp_idx = -1;
    std::vector<int> hpass;
    bool bad_header = false;
    for (size_t j = 0; j < f.blk[h].ins.size(); j++) {
      const Ins &i = f.blk[h].ins[j];
      if (i.op == Nop) continue;
      if (i.op == Cmp && i.to == f.blk[h].jarg && (i.acls == L || i.acls == W) &&
          (i.cc == CcNE || i.cc == CcE || i.cc == CcL || i.cc == CcGE || i.cc == CcB || i.cc == CcAE ||
           i.cc == CcG || i.cc == CcLE || i.cc == CcA || i.cc == CcBE)) {
        if (hcmp_idx >= 0) bad_header = true;
        hcmp_idx = (int)j;
      } else if (i.op == Copy || i.op == Ext) hpass.push_back((int)j);
      else bad_header = true;
    }
    if (bad_header || hcmp_idx < 0) continue;
    const Ins &hc = f.blk[h].ins[(size_t)hcmp_idx];
    // CcNE / CcL / CcB / CcG / CcA: the body is on the true edge; CcE / CcGE / CcAE / CcLE / CcBE:
    // on the false edge. The counter tests run the body while i < end (upward: CcL / CcGE / CcB /
    // CcAE) or while i > end (downward: CcG / CcLE / CcA / CcBE); CcNE / CcE is a pointer-end one.
    const bool is_counter = hc.cc == CcL || hc.cc == CcGE || hc.cc == CcB || hc.cc == CcAE ||
                            hc.cc == CcG || hc.cc == CcLE || hc.cc == CcA || hc.cc == CcBE;
    const bool is_down = hc.cc == CcG || hc.cc == CcLE || hc.cc == CcA || hc.cc == CcBE;
    const bool signed_test = hc.cc == CcL || hc.cc == CcGE || hc.cc == CcLE || hc.cc == CcG;
    int32_t first_body = -1, exit_blk = -1;
    if (hc.cc == CcNE || hc.cc == CcL || hc.cc == CcB || hc.cc == CcG || hc.cc == CcA) { first_body = f.blk[h].s1; exit_blk = f.blk[h].s2; }
    else { first_body = f.blk[h].s2; exit_blk = f.blk[h].s1; }
    if (first_body < 0 || first_body == h || exit_blk == first_body || exit_blk == h) continue;

    // Body must be a simple linear chain of Jjmp blocks from first_body to latch -> h.
    std::vector<int32_t> chain;
    for (int32_t cur = first_body; cur != h; cur = f.blk[cur].s1) {
      if (cur < 0 || chain.size() >= 8) { chain.clear(); break; }
      const Blk &cb = f.blk[cur];
      if (cb.pred.size() != 1 || cb.jt != Jjmp || cb.eh >= 0 || cb.pad >= 0 || cb.wide || !cb.phi.empty()) {
        chain.clear();
        break;
      }
      chain.push_back(cur);
    }
    if (chain.empty() || chain.back() != latch) continue;
    auto in_chain = [&](int32_t b) { return std::find(chain.begin(), chain.end(), b) != chain.end(); };

    // Identify the induction phi and loop-invariant `end`, following header pass-throughs
    // (Copy/Ext) back to a phi or an invariant. Exactly one comparison operand is the phi.
    auto trace = [&](Ref r, bool &is_phi, bool &had_ext) -> Ref {
      is_phi = false; had_ext = false;
      std::vector<Ref> seen;
      while (r > 0 && f.tmp[r].blk == h && f.tmp[r].ins >= 0) {
        const Ins &di = f.blk[h].ins[(size_t)f.tmp[r].ins];
        if (di.op != Copy && di.op != Ext) return 0;
        if (di.op == Ext) had_ext = true;
        if (std::find(seen.begin(), seen.end(), r) != seen.end()) return 0;
        seen.push_back(r);
        r = di.a;
      }
      if (r > 0 && f.tmp[r].blk == h && f.tmp[r].ins < 0) is_phi = true;
      return r;
    };
    bool a_phi, b_phi, a_ext, b_ext;
    Ref ra = trace(hc.a, a_phi, a_ext), rb = trace(hc.b, b_phi, b_ext);
    if (!ra || !rb || a_phi == b_phi) continue;
    int p_phi = -1;
    Ref end = a_phi ? rb : ra;   // the traced root of the non-phi operand
    for (size_t pi = 0; pi < f.blk[h].phi.size(); pi++)
      if (f.blk[h].phi[pi].to == (a_phi ? ra : rb)) { p_phi = (int)pi; break; }
    if (p_phi < 0 || end == 0) continue;   // (end may be a negative number ref: a constant bound)
    // A pointer-end loop needs `end` built in pre (see below) and no Ext crossed on the bound
    // side; a counter's bound may be any value defined before pre (an argument, a constant, or
    // an earlier block) -- the guard arithmetic below only reads it in pre.
    auto before_pre = [&](Ref r) { return r <= 0 || f.isnum(r) || f.tmp[r].blk < 0 || f.tmp[r].blk == pre || dom(f.tmp[r].blk, pre); };
    if (!is_counter && (end <= 0 || (a_phi && b_ext) || (!a_phi && a_ext) || f.tmp[end].blk != pre || f.tmp[end].ins < 0)) continue;
    if (is_counter && !before_pre(end)) continue;

    // Check the induction step in chain: Add by a constant, or Sub from it, with |sc| <= 64
    // (positive for an upward or pointer-end loop, negative for a downward one).
    const Phi &pp = f.blk[h].phi[(size_t)p_phi];
    int pre_i = pp.blk[0] == pre ? 0 : 1, lat_i = 1 - pre_i;
    Ref p_init = pp.arg[(size_t)pre_i], p_next = pp.arg[(size_t)lat_i];
    if (p_next <= 0 || !in_chain(f.tmp[p_next].blk) || f.tmp[p_next].ins < 0) continue;
    const uint8_t phi_cls = pp.cls;   // the phi's class, not the comparison's: they differ via Ext
    const Ins &pinc = f.blk[f.tmp[p_next].blk].ins[(size_t)f.tmp[p_next].ins];
    int64_t step = 0;
    if (pinc.op == Add && pinc.cls == phi_cls) {
      if (pinc.a == pp.to && f.isnum(pinc.b)) step = f.num(pinc.b);
      else if (pinc.b == pp.to && f.isnum(pinc.a)) step = f.num(pinc.a);
      else continue;
    } else if (pinc.op == Sub && pinc.cls == phi_cls && pinc.a == pp.to && f.isnum(pinc.b)) {
      step = -f.num(pinc.b);
    } else continue;
    // A power of two only for the pointer mask below; a counter's guard divides instead (see below).
    if (step == 0 || step > 64 || step < -64 || (is_down ? step >= 0 : step <= 0) ||
        (!is_counter && (step & (step - 1)) != 0)) continue;
    const int64_t sc = step < 0 ? -step : step;   // the step's magnitude

    // A counter loop needs only p_init defined before pre; the guard arithmetic below proves the
    // unrolled range in 64 bits, so the bound's form does not matter.
    Ref off = 0;
    if (is_counter) {
      if (!before_pre(p_init)) continue;
    } else {
    // Verify `end` in preheader is `Add(p_init, off)` with non-negative multiple of `sc`
    // (guarantees non-wrapping pointer range and exact divisibility by `sc`, e.g. from ivsr).
    const Ins &eadd = f.blk[pre].ins[(size_t)f.tmp[end].ins];
    if (eadd.op != Add || eadd.cls != L) continue;
    if (eadd.a == p_init) off = eadd.b;
    else if (eadd.b == p_init) off = eadd.a;
    else continue;
    bool safe_off = false;
    if (f.isnum(off)) {
      int64_t v = f.num(off);
      safe_off = v >= 0 && v <= (int64_t)INT32_MAX * sc && (v % sc) == 0;
    } else if (off > 0 && f.tmp[off].blk == pre && f.tmp[off].ins >= 0) {
      const Ins &oi_ins = f.blk[pre].ins[(size_t)f.tmp[off].ins];
      Ref base_n = 0;
      if (sc == 1) base_n = off;
      else if (oi_ins.op == Shl && oi_ins.cls == L && f.isnum(oi_ins.b) && (1LL << f.num(oi_ins.b)) == sc) base_n = oi_ins.a;
      else if (oi_ins.op == Mul && oi_ins.cls == L && f.isnum(oi_ins.b) && f.num(oi_ins.b) == sc) base_n = oi_ins.a;
      if (base_n > 0 && f.tmp[base_n].blk == pre && f.tmp[base_n].ins >= 0) {
        const Ins &ex = f.blk[pre].ins[(size_t)f.tmp[base_n].ins];
        if (ex.op == Ext && ex.cls == L && ex.size == 4 && ex.a > 0 && f.tmp[ex.a].blk == pre && f.tmp[ex.a].ins >= 0) {
          const Ins &sel = f.blk[pre].ins[(size_t)f.tmp[ex.a].ins];
          if (sel.op == Select && f.isnum(sel.b) && f.num(sel.b) == 0) safe_off = true;
        }
      }
    }
    if (!safe_off) continue;
    }  // !is_counter

    // Check body size and safety (no calls, allocs, atomics, blits, or vector ops).
    int nbins = 0;
    bool bad = false;
    std::vector<Ins> body_ins;
    for (int32_t cb : chain)
      for (const Ins &i : f.blk[cb].ins) {
        if (i.op == Nop) continue;
        nbins++;
        if (i.op == Call || i.op == Alloc || i.op == Tlv || i.op == Vastart ||
            i.op == Xadd || i.op == Cmpxchg0 || i.op == Cmpxchg1 || i.op == Vload || i.op == Blit ||
            i.op == Maskload || i.op == Maskstore || i.cls == X || i.cls == Y || i.cls == Z) {
          bad = true;
          break;
        }
        body_ins.push_back(i);
      }
    if (bad || nbins < 2 || nbins > 10) continue;
    if (!profitable(opt, {8, nbins * 16, f.blk[h].depth})) continue;

    // Create a single bottom-tested 4x unrolled loop block UB:
    //   pre: aligned = off & ~(U*sc - 1); uend = p_init + aligned; jnz (aligned != 0), UB, H
    //   UB:  phi(pre: init, UB: next); 4 copies of body; jnz (cur_p != uend), UB, H
    //   H:   phi(pre: init, UB: next, latch: latch) -- scalar remainder (0..3 iters)
    const int U = opt.unroll;
    const size_t nphi = f.blk[h].phi.size();

    int32_t ub = (int32_t)f.blk.size();
    f.blk.emplace_back();
    f.blk[ub].loc = f.blk[first_body].loc;

    // Preheader: compute aligned & uend; branch to UB if aligned != 0, else H.
    Ref aligned = f.newtmp(L), uend = f.newtmp(L), has_u = f.newtmp(W);
    {
      auto emit = [&](Ins i) { f.blk[pre].ins.push_back(i); f.tmp[i.to].blk = pre; };
      if (is_counter) {
        // In 64 bits: d = end - init, aligned = d rounded down to a multiple of U*sc,
        // uend = init + aligned. UB runs only when d >= U*sc (at least one whole copy),
        // so uend never passes end and cur never wraps, whatever the bound's form.
        const bool sgn = signed_test;
        auto ext64 = [&](Ref r) -> Ref {
          if (f.isnum(r)) return f.number(f.num(r));
          if (f.tmp[r].cls == L) return r;
          Ref e = f.newtmp(L);
          Ins x; x.op = Ext; x.cls = L; x.size = 4; x.sign = sgn; x.to = e; x.a = r;
          emit(x);
          return e;
        };
        Ref init64 = ext64(p_init), end64 = ext64(end), d = f.newtmp(L);
        Ins s0; s0.op = Sub; s0.cls = L; s0.to = d; s0.a = is_down ? init64 : end64; s0.b = is_down ? end64 : init64; emit(s0);
        // aligned = d rounded down to a multiple of U*sc, by division (any sc, not only powers of
        // two). d < U*sc (including negative) makes has_u false, so UB never runs on a bad uend.
        Ref nfull = f.newtmp(L);
        Ins dv; dv.op = Div; dv.cls = L; dv.to = nfull; dv.a = d; dv.b = f.number((int64_t)U * sc); emit(dv);
        Ins a0; a0.op = Mul; a0.cls = L; a0.to = aligned; a0.a = nfull; a0.b = f.number((int64_t)U * sc); emit(a0);
        Ins a1; a1.op = is_down ? Sub : Add; a1.cls = L; a1.to = uend; a1.a = init64; a1.b = aligned; emit(a1);
        Ins c0; c0.op = Cmp; c0.cls = W; c0.acls = L; c0.cc = CcGE; c0.to = has_u; c0.a = d; c0.b = f.number((int64_t)U * sc); emit(c0);
      } else {
        Ins a0, a1, c0;
        a0.op = And; a0.cls = L; a0.to = aligned; a0.a = off; a0.b = f.number(-(int64_t)(U * sc));
        a1.op = Add; a1.cls = L; a1.to = uend; a1.a = p_init; a1.b = aligned;
        c0.op = Cmp; c0.cls = W; c0.acls = L; c0.cc = CcNE; c0.to = has_u; c0.a = aligned; c0.b = f.number(0);
        emit(a0); emit(a1); emit(c0);
      }
      f.blk[pre].jt = Jnz; f.blk[pre].jarg = has_u; f.blk[pre].s1 = ub; f.blk[pre].s2 = h;
    }

    // Build UB phis from {pre, ub}.
    std::vector<Ref> orig_to(nphi), orig_latch(nphi), cur(nphi);
    for (size_t pi = 0; pi < nphi; pi++) {
      const Phi &qp = f.blk[h].phi[pi];
      int qpre = qp.blk[0] == pre ? 0 : 1, qlat = 1 - qpre;
      orig_to[pi] = qp.to;
      orig_latch[pi] = qp.arg[(size_t)qlat];
      Ref ut = f.newtmp(qp.cls);
      cur[pi] = ut;
      f.tmp[ut].blk = ub;
      Phi up;
      up.to = ut;
      up.cls = qp.cls;
      up.blk = {pre, ub};
      up.arg = {qp.arg[(size_t)qpre], 0};
      f.blk[ub].phi.push_back(std::move(up));
    }

    // Emit U sequential copies of body_ins into UB.
    std::vector<Ref> vmap(f.tmp.size(), 0);
    auto mapref = [&](Ref r) -> Ref { return r > 0 && (size_t)r < vmap.size() && vmap[(size_t)r] ? vmap[(size_t)r] : r; };
    for (int u = 0; u < U; u++) {
      std::fill(vmap.begin(), vmap.end(), 0);
      for (size_t pi = 0; pi < nphi; pi++) vmap[(size_t)orig_to[pi]] = cur[pi];
      for (int hpi : hpass) {   // header pass-throughs, remapped onto this copy's phi values
        Ins ci = f.blk[h].ins[(size_t)hpi];
        ci.a = mapref(ci.a);
        if (ci.to > 0) {
          Ref nt = f.newtmp(f.tmp[ci.to].cls);
          if ((size_t)ci.to >= vmap.size()) vmap.resize((size_t)ci.to + 1, 0);
          vmap[(size_t)ci.to] = nt;
          ci.to = nt;
          f.tmp[nt].blk = ub;
        }
        f.blk[ub].ins.push_back(ci);
      }
      for (Ins ci : body_ins) {
        ci.a = mapref(ci.a);
        ci.b = mapref(ci.b);
        if (ci.op == Select) ci.aux = mapref(ci.aux);
        if (ci.to > 0) {
          Ref nt = f.newtmp(f.tmp[ci.to].cls);
          if ((size_t)ci.to >= vmap.size()) vmap.resize((size_t)ci.to + 1, 0);
          vmap[(size_t)ci.to] = nt;
          ci.to = nt;
          f.tmp[nt].blk = ub;
        }
        f.blk[ub].ins.push_back(ci);
      }
      for (size_t pi = 0; pi < nphi; pi++) cur[pi] = mapref(orig_latch[pi]);
    }
    for (size_t pi = 0; pi < nphi; pi++) f.blk[ub].phi[pi].arg[1] = cur[pi];

    // Bottom-tested branch at end of UB: if cur_p != uend -> UB, else H (remainder).
    // uend is a 64-bit value; a W counter is extended to L (signedness of the header test) first.
    Ref bottom_a = cur[(size_t)p_phi];
    if (is_counter && phi_cls == W) {
      Ref ex = f.newtmp(L);
      Ins e; e.op = Ext; e.cls = L; e.size = 4; e.sign = signed_test; e.to = ex; e.a = bottom_a;
      f.tmp[ex].blk = ub;
      f.blk[ub].ins.push_back(e);
      bottom_a = ex;
    }
    Ref uc = f.newtmp(W);
    Ins cmp;
    cmp.op = Cmp; cmp.cls = W; cmp.acls = L; cmp.cc = CcNE; cmp.to = uc; cmp.a = bottom_a; cmp.b = uend;
    f.blk[ub].ins.push_back(cmp);
    f.tmp[uc].blk = ub;
    f.blk[ub].jt = Jnz; f.blk[ub].jarg = uc; f.blk[ub].s1 = ub; f.blk[ub].s2 = h;

    // Add UB as a predecessor to H's phis (H still receives pre for 0 unrolled iters).
    for (size_t pi = 0; pi < nphi; pi++) {
      Phi &qp = f.blk[h].phi[pi];
      qp.blk.push_back(ub);
      qp.arg.push_back(cur[pi]);
    }
    return true;
  }
  return any;
}

// Rotate top-tested pointer-end loops (from ivsr) into bottom-tested loops
// with an entry guard in the preheader, eliminating the unconditional latch jmp.
static bool rotate_ivsr(Fn &f, const Options &opt) {
  if (opt.words() || opt.code16) return false;
  auto dom = [&](int32_t a, int32_t b) { return f.blk[a].dpre <= f.blk[b].dpre && f.blk[b].dpre < f.blk[a].dpost; };
  for (size_t oi = f.order.size(); oi-- > 0;) {
    int32_t h = f.order[oi];
    if (f.blk[h].loop != h || f.blk[h].wide || f.blk[h].cold || f.blk[h].eh >= 0 || f.blk[h].pad >= 0 || f.blk[h].jt != Jnz) continue;
    if (f.blk[h].pred.size() != 2) continue;
    int32_t pre = -1, latch = -1;
    for (int32_t p : f.blk[h].pred) {
      if (dom(h, p)) latch = p;
      else pre = p;
    }
    if (pre < 0 || latch < 0 || latch == h) continue;
    if (f.blk[pre].jt != Jjmp || f.blk[pre].s1 != h || f.blk[pre].eh >= 0) continue;
    if (f.blk[latch].jt != Jjmp || f.blk[latch].s1 != h || f.blk[latch].eh >= 0) continue;

    int hcmp_idx = -1, hnonnop = 0;
    for (size_t j = 0; j < f.blk[h].ins.size(); j++) {
      const Ins &i = f.blk[h].ins[j];
      if (i.op == Nop) continue;
      hnonnop++;
      if (i.op == Cmp && i.to == f.blk[h].jarg && i.acls == L && (i.cc == CcNE || i.cc == CcE)) hcmp_idx = (int)j;
    }
    if (hnonnop != 1 || hcmp_idx < 0) continue;
    const Ins hc = f.blk[h].ins[(size_t)hcmp_idx];
    int32_t s1 = f.blk[h].s1, s2 = f.blk[h].s2;
    if (s1 < 0 || s2 < 0 || s1 == s2 || s1 == h || s2 == h) continue;
    bool s1_in = dom(s1, latch), s2_in = dom(s2, latch);
    if (s1_in == s2_in) continue;
    bool body_on_true = s1_in;
    int32_t first_body = body_on_true ? s1 : s2;
    int32_t exit_blk = body_on_true ? s2 : s1;
    if (f.blk[first_body].pred.size() != 1 || f.blk[first_body].pred[0] != h || !f.blk[first_body].phi.empty() || f.blk[first_body].pad >= 0) continue;
    if (f.blk[exit_blk].pred.size() != 1 || f.blk[exit_blk].pred[0] != h || !f.blk[exit_blk].phi.empty() || f.blk[exit_blk].pad >= 0) continue;

    int p_phi = -1;
    Ref end = 0;
    for (size_t pi = 0; pi < f.blk[h].phi.size(); pi++) {
      Ref t = f.blk[h].phi[pi].to;
      if (t == hc.a && f.blk[h].phi[pi].cls == L) { p_phi = (int)pi; end = hc.b; break; }
      if (t == hc.b && f.blk[h].phi[pi].cls == L) { p_phi = (int)pi; end = hc.a; break; }
    }
    if (p_phi < 0) continue;
    if (end > 0 && (f.tmp[end].blk < 0 || !dom(f.tmp[end].blk, pre))) continue;
    if (!profitable(opt, {2, 4, f.blk[h].depth})) continue;

    // The comparison goes with H's test: nothing else may read it (behind the loop, a test of the same pointer is the same value).
    count_uses(f);
    if (f.tmp[hc.to].nuse != 1) continue;

    // Ensure every use of H's phis outside the loop is dominated by exit_blk
    // (if the loop also has an early-break exit that merges with exit_blk, moving
    // H's phis to first_body would break dominance at the merge block).
    bool unsafe_use = false;
    for (const Phi &qp : f.blk[h].phi) {
      for (int32_t bi : f.order) {
        if (bi == h) continue;
        const Blk &b = f.blk[bi];
        for (const Phi &ep : b.phi)
          for (size_t k = 0; k < ep.arg.size(); k++)
            if (ep.arg[k] == qp.to && !dom(first_body, ep.blk[k]) && !dom(exit_blk, ep.blk[k])) unsafe_use = true;
        if (dom(first_body, bi) || dom(exit_blk, bi)) continue;
        if (b.jarg == qp.to) unsafe_use = true;
        for (const Ins &i : b.ins) {
          if (i.op == Nop) continue;
          if (i.a == qp.to || i.b == qp.to || ((i.op == Select || i.op == Maskstore) && i.aux == qp.to)) unsafe_use = true;
          if (i.op == Call) {
            const CallInfo &ci = f.calls[i.aux];
            if (ci.env == qp.to) unsafe_use = true;
            for (const Arg &a : ci.args) if (a.r == qp.to) unsafe_use = true;
          }
        }
        if (unsafe_use) break;
      }
      if (unsafe_use) break;
    }
    if (unsafe_use) continue;

    // Move H's phis to first_body, and materialize exit phis in exit_blk for any
    // H-phi that is live after the loop.
    std::vector<Phi> hphis = std::move(f.blk[h].phi);
    f.blk[h].phi.clear();
    std::vector<Ref> exit_rep(f.tmp.size(), 0);
    for (const Phi &qp : hphis) {
      int qpre = qp.blk[0] == pre ? 0 : 1, qlat = 1 - qpre;
      bool used_out = false;
      for (int32_t bi : f.order) {
        const Blk &b = f.blk[bi];
        for (const Phi &ep : b.phi)
          for (size_t k = 0; k < ep.arg.size(); k++)
            if (ep.arg[k] == qp.to && dom(exit_blk, ep.blk[k])) used_out = true;
        if (!dom(exit_blk, bi)) continue;
        if (b.jarg == qp.to) used_out = true;
        for (const Ins &i : b.ins) {
          if (i.op == Nop) continue;
          if (i.a == qp.to || i.b == qp.to || ((i.op == Select || i.op == Maskstore) && i.aux == qp.to)) used_out = true;
          if (i.op == Call) {
            const CallInfo &ci = f.calls[i.aux];
            if (ci.env == qp.to) used_out = true;
            for (const Arg &a : ci.args) if (a.r == qp.to) used_out = true;
          }
        }
        if (used_out) break;
      }
      if (used_out) {
        Ref et = f.newtmp(qp.cls);
        f.tmp[et].blk = exit_blk;
        Phi ep;
        ep.to = et;
        ep.cls = qp.cls;
        ep.blk = {pre, latch};
        ep.arg = {qp.arg[(size_t)qpre], qp.arg[(size_t)qlat]};
        f.blk[exit_blk].phi.push_back(std::move(ep));
        exit_rep[(size_t)qp.to] = et;
      }
    }
    auto rw = [&](Ref &r) { if (r > 0 && (size_t)r < exit_rep.size() && exit_rep[(size_t)r]) r = exit_rep[(size_t)r]; };
    for (int32_t bi : f.order) {
      Blk &b = f.blk[bi];
      if (bi != exit_blk)
        for (Phi &ep : b.phi)
          for (size_t k = 0; k < ep.arg.size(); k++)
            if (dom(exit_blk, ep.blk[k])) rw(ep.arg[k]);
      if (!dom(exit_blk, bi)) continue;
      rw(b.jarg);
      for (Ins &i : b.ins) {
        if (i.op == Nop) continue;
        rw(i.a);
        rw(i.b);
        if (i.op == Select || i.op == Maskstore) rw(i.aux);
        if (i.op == Call) {
          CallInfo &ci = f.calls[i.aux];
          rw(ci.env);
          for (Arg &a : ci.args) rw(a.r);
        }
      }
    }
    for (Phi &qp : hphis) f.tmp[qp.to].blk = first_body;
    f.blk[first_body].phi = std::move(hphis);

    const Phi &pp = f.blk[first_body].phi[(size_t)p_phi];
    int ppre = pp.blk[0] == pre ? 0 : 1, plat = 1 - ppre;
    Ref p_init = pp.arg[(size_t)ppre], p_latch = pp.arg[(size_t)plat];

    Ref c0 = f.newtmp(W), c1 = f.newtmp(W);
    Ins cmp0 = hc, cmp1 = hc;
    cmp0.to = c0; cmp0.a = p_init; cmp0.b = end;
    cmp1.to = c1; cmp1.a = p_latch; cmp1.b = end;
    f.blk[pre].ins.push_back(cmp0);
    f.tmp[c0].blk = pre;
    f.blk[pre].jt = Jnz; f.blk[pre].jarg = c0;
    f.blk[pre].s1 = body_on_true ? first_body : exit_blk;
    f.blk[pre].s2 = body_on_true ? exit_blk : first_body;

    f.blk[latch].ins.push_back(cmp1);
    f.tmp[c1].blk = latch;
    f.blk[latch].jt = Jnz; f.blk[latch].jarg = c1;
    f.blk[latch].s1 = body_on_true ? first_body : exit_blk;
    f.blk[latch].s2 = body_on_true ? exit_blk : first_body;

    return true;
  }
  return false;
}

// Hoist loop-invariant symbol addresses used in Add inside call-free loops into
// the loop preheader so x64-isel can fold scaled indices (base, idx, scale) and
// avoid repeating `lea sym(%rip)` on every iteration.
static void hoist_syms(Fn &f, const Options &opt) {
  if (opt.words() || opt.abs) return;
  auto dom = [&](int32_t a, int32_t b) { return f.blk[a].dpre <= f.blk[b].dpre && f.blk[b].dpre < f.blk[a].dpost; };
  std::vector<int32_t> mark(f.blk.size(), -1), work, body;
  for (size_t oi = f.order.size(); oi-- > 0;) {
    int32_t h = f.order[oi];
    if (f.blk[h].loop != h || f.blk[h].cold) continue;
    int32_t pre = -1, npre = 0;
    work.clear();
    for (int32_t p : f.blk[h].pred) {
      if (dom(h, p)) work.push_back(p);
      else pre = p, npre++;
    }
    if (work.empty() || npre != 1 || f.blk[pre].eh >= 0) continue;
    body.clear();
    mark[h] = h;
    body.push_back(h);
    while (!work.empty()) {
      int32_t b = work.back();
      work.pop_back();
      if (mark[b] == h) continue;
      mark[b] = h;
      body.push_back(b);
      for (int32_t p : f.blk[b].pred) work.push_back(p);
    }
    bool call = false;
    for (int32_t b : body)
      for (const Ins &i : f.blk[b].ins)
        if (i.op == Call) { call = true; break; }
    if (call) continue;
    int max_hoist = std::min(4, loop_gpr_headroom(f, opt, h, body, mark));
    if (max_hoist <= 0) continue;
    // Rank symbols by use count in the loop so the hottest ones get registers first
    std::vector<std::pair<Ref, int>> sym_uses;
    auto tally = [&](Ref r) {
      if (r >= 0) return;
      const Con &c = f.con[~r];
      if (c.sym < 0 || c.thread) return;
      for (auto &kv : sym_uses)
        if (f.con[~kv.first] == c) { kv.second++; return; }
      sym_uses.push_back({r, 1});
    };
    for (int32_t b : body)
      for (const Ins &i : f.blk[b].ins)
        if (i.op == Add && i.cls == L) {
          tally(i.a);
          tally(i.b);
        }
    if (sym_uses.empty()) continue;
    std::stable_sort(sym_uses.begin(), sym_uses.end(), [](const auto &x, const auto &y) { return x.second > y.second; });
    if ((int)sym_uses.size() > max_hoist) sym_uses.resize(max_hoist);
    std::vector<std::pair<Ref, Ref>> hoisted;   // (sym_con, tmp)
    for (auto &kv : sym_uses) {
      Ref r = kv.first;
      Ref t = f.newtmp(L);
      Ins cp;
      cp.op = Copy;
      cp.cls = L;
      cp.to = t;
      cp.a = r;
      f.blk[pre].ins.push_back(cp);
      f.tmp[t].blk = pre;
      hoisted.push_back({r, t});
    }
    auto replace = [&](Ref &r) {
      if (r >= 0) return;
      const Con &c = f.con[~r];
      if (c.sym < 0 || c.thread) return;
      for (auto &kv : hoisted)
        if (f.con[~kv.first] == c) { r = kv.second; return; }
    };
    for (int32_t b : body)
      for (Ins &i : f.blk[b].ins)
        if (i.op == Add && i.cls == L) {
          replace(i.a);
          replace(i.b);
        }
  }
}

// A block that only chooses values for the block it jumps to (phis, no instruction, each phi read by one phi of that block
// on this edge) is left out: its predecessors jump there with their own values. A flag that several tests in a row may
// clear is then a phi of constants at its test, which jumpthread takes (the IL of `ok = 0; if (a) { if (b) ok = 1; } if (ok)`
// has a join behind each `if`).
static bool forward_joins(Fn &f) {
  bool any = false, counted = false;
  for (int32_t ei : f.order) {
    Blk &e = f.blk[ei];
    if (ei == 0 || e.rpo < 0 || e.jt != Jjmp || e.s1 < 0 || e.s1 == ei || e.pad >= 0 || e.eh >= 0) continue;
    if (e.wide || e.zero || !e.tab.empty() || e.loop == ei || e.pred.empty()) continue;
    const int32_t si = e.s1;
    Blk &s = f.blk[si];
    if (s.pad >= 0 || s.loop == si || s.loop != e.loop || s.rare != e.rare || (e.phi.empty() && s.phi.empty())) continue;
    bool ok = true;
    for (const Ins &i : e.ins) ok = ok && i.op == Nop;
    for (int32_t p : e.pred) {
      const Blk &pb = f.blk[p];
      ok = ok && p != ei && pb.rpo >= 0 && pb.tab.empty() && pb.jt != Jtab && pb.eh != ei && pb.s1 != si && pb.s2 != si;
      ok = ok && std::count(e.pred.begin(), e.pred.end(), p) == 1 && std::find(s.pred.begin(), s.pred.end(), p) == s.pred.end();
    }
    if (!ok) continue;
    if (!counted) count_uses(f), counted = true;
    // each phi of E: read once, by a phi of S of its class, for the edge from E
    for (const Phi &p : e.phi) {
      int found = 0;
      for (const Phi &q : s.phi)
        for (size_t k = 0; k < q.blk.size(); k++)
          if (q.blk[k] == ei && q.arg[k] == p.to) found += q.cls == p.cls ? 1 : 2;
      ok = ok && found == 1 && f.tmp[p.to].nuse == 1;
    }
    if (!ok) continue;
    const std::vector<int32_t> preds = e.pred;
    for (Phi &q : s.phi) {
      size_t k = 0;
      while (k < q.blk.size() && q.blk[k] != ei) k++;
      if (k == q.blk.size()) continue;
      const Ref v = q.arg[k];
      const Phi *from = nullptr;
      for (const Phi &p : e.phi)
        if (p.to == v) from = &p;
      q.blk.erase(q.blk.begin() + (long)k);
      q.arg.erase(q.arg.begin() + (long)k);
      for (int32_t p : preds) {
        Ref r = v;
        if (from)
          for (size_t j = 0; j < from->blk.size(); j++)
            if (from->blk[j] == p) r = from->arg[j];
        q.blk.push_back(p);
        q.arg.push_back(r);
      }
    }
    for (int32_t p : preds) {
      Blk &pb = f.blk[p];
      if (pb.s1 == ei) pb.s1 = si;
      if (pb.s2 == ei) pb.s2 = si;
      s.pred.push_back(p);
    }
    s.pred.erase(std::remove(s.pred.begin(), s.pred.end(), ei), s.pred.end());
    e.pred.clear();
    e.phi.clear();
    any = true;
  }
  return any;
}

// A block that does nothing but branch on a value that a block before it has branched on already (`c = a < b; if (c) x = 20;
// else x = 0; if (c) ...`, as the IL of a comparison's value and its test has it): the block on each way of the first
// branch jumps to where the second one goes for it. Before Opt::sink, which would give the second block the stores of
// both ways.
static bool thread_known(Fn &f) {
  bool any = false, counted = false;
  auto dom = [&](int32_t a, int32_t b) { return f.blk[a].dpre <= f.blk[b].dpre && f.blk[b].dpre < f.blk[a].dpost; };
  auto bare = [&](const Blk &b) {
    if (b.rpo < 0 || b.pad >= 0 || b.eh >= 0 || b.wide || b.zero || !b.tab.empty()) return false;
    for (const Ins &i : b.ins)
      if (i.op != Nop) return false;
    return true;
  };
  for (int32_t bi : f.order) {
    Blk &b = f.blk[bi];
    if (bi == 0 || !b.phi.empty() || !bare(b)) continue;
    // the branch: B's own, or that of the block B jumps to with the value (a phi there that only the branch reads)
    int32_t ji = bi, phis = bi;
    Ref c = b.jarg, chosen = 0;
    if (b.jt == Jjmp && b.s1 > 0 && b.s1 != bi) {
      const int32_t at = b.s1;   // where the phi is; the branch may be behind empty blocks that only it leads to
      const Blk &m = f.blk[at];
      if (m.phi.size() != 1 || !bare(m) || m.loop == at) continue;
      ji = phis = at;
      for (int n = 0; n < 8 && f.blk[ji].jt == Jjmp; n++) {
        const int32_t next = f.blk[ji].s1;
        if (next <= 0 || next == at || next == bi || f.blk[next].pred.size() != 1 || !f.blk[next].phi.empty() || !bare(f.blk[next]) ||
            f.blk[next].loop == next)
          break;
        ji = next;
      }
      const Blk &j = f.blk[ji];
      if (j.jt != Jnz || m.phi[0].to != j.jarg) continue;
      if (!counted) count_uses(f), counted = true;
      if (f.tmp[j.jarg].nuse != 1) continue;
      chosen = j.jarg, c = 0;
      for (size_t k = 0; k < m.phi[0].blk.size(); k++)
        if (m.phi[0].blk[k] == bi) c = m.phi[0].arg[k];
    } else if (b.jt != Jnz)
      continue;
    const Blk &j = f.blk[ji];
    if (c <= 0 || j.s1 == j.s2 || j.s1 < 0 || j.s2 < 0) continue;
    const std::vector<int32_t> preds = b.pred;
    for (int32_t pi : preds) {
      Blk &p = f.blk[pi];
      if (pi == bi || pi == ji || p.rpo < 0 || p.jt != Jjmp || p.s1 != bi || p.eh >= 0 || !p.tab.empty() || p.pred.size() != 1) continue;
      if (std::count(preds.begin(), preds.end(), pi) != 1) continue;
      const Blk &h = f.blk[p.pred[0]];
      if (h.jt != Jnz || h.jarg != c || h.s1 == h.s2 || (h.s1 == pi) == (h.s2 == pi) || h.eh >= 0) continue;
      const int32_t target = h.s1 == pi ? j.s1 : j.s2;
      Blk &t = f.blk[target];
      if (target == bi || target == ji || target == phis || target == 0 || target == pi || t.pad >= 0) continue;
      if (t.loop >= 0 && target != t.loop && !dom(t.loop, pi)) continue;   // (no second way into a loop)
      if (std::find(t.pred.begin(), t.pred.end(), pi) != t.pred.end()) continue;
      for (Phi &q : t.phi) {
        Ref v = 0;
        for (size_t k = 0; k < q.blk.size(); k++)
          if (q.blk[k] == ji) v = q.arg[k];
        if (chosen && v == chosen) v = c;
        q.blk.push_back(pi);
        q.arg.push_back(v);
      }
      p.s1 = target;
      t.pred.push_back(pi);
      b.pred.erase(std::remove(b.pred.begin(), b.pred.end(), pi), b.pred.end());
      any = true;
    }
  }
  return any;
}

// Jump threading: when a block B has no side-effecting instructions (empty, or a single Cmp feeding its Jnz)
// and a predecessor P jumps unconditionally to B with incoming Phi value(s) that determine B's Jnz outcome,
// redirect P directly to the known successor of B and update Phis accordingly.
static bool jumpthread(Fn &f, const Options &opt) {
  bool any = false, counted = false;
  const bool moves = opt.arch != R64 && (!opt.words() || opt.mips);   // (ifconvert's)
  // The join of the two ways from H's branch, if they do nothing but choose integers (or nothing): ifconvert takes that. Else -1.
  auto choice = [&](int32_t h) -> int32_t {
    const Blk &head = f.blk[h];
    if (head.jt != Jnz || head.s1 == head.s2 || head.s1 < 0 || head.s2 < 0 || head.eh >= 0) return -1;
    const int32_t x = head.s1, y = head.s2;
    auto empty = [&](int32_t s) {
      const Blk &e = f.blk[s];
      if (e.pred.size() != 1 || e.jt != Jjmp || !e.phi.empty() || e.pad >= 0 || e.eh >= 0) return false;
      for (const Ins &i : e.ins)
        if (i.op != Nop) return false;
      return true;
    };
    const int32_t j = empty(x) && f.blk[x].s1 == y ? y : empty(y) && f.blk[y].s1 == x ? x : empty(x) && empty(y) && f.blk[x].s1 == f.blk[y].s1 ? f.blk[x].s1 : -1;
    if (j <= 0 || f.blk[j].pred.size() != 2 || f.blk[j].phi.size() > 2) return -1;
    for (const Phi &p : f.blk[j].phi)
      if (isfp(p.cls)) return -1;
    return j;
  };
  auto dom = [&](int32_t a, int32_t b) {
    return f.blk[a].dpre <= f.blk[b].dpre && f.blk[b].dpre < f.blk[a].dpost;
  };
  for (int32_t bi : f.order) {
    Blk &b = f.blk[bi];
    if (bi == 0 || b.rpo < 0 || b.jt != Jnz || b.s1 == b.s2 || b.s1 < 0 || b.s2 < 0) continue;
    if (b.pad >= 0 || b.eh >= 0 || b.wide || b.zero || b.phi.empty() || b.jarg <= 0) continue;
    // A clamp (min and then max) whose value is not used: a jump that skips the second choice on the way that knows its
    // answer leaves branches around nothing, which the vectorizer does not take. ifconvert drops both choices.
    if (moves && b.pred.size() == 2) {
      const int32_t after = choice(bi);
      bool chosen = false;
      if (after >= 0 && f.blk[after].phi.empty())
        for (int32_t p : b.pred) {
          const Blk &pb = f.blk[p];
          const int32_t h = pb.jt == Jnz ? p : pb.pred.size() == 1 ? pb.pred[0] : -1;
          chosen = chosen || (h >= 0 && choice(h) == bi);
        }
      if (chosen) continue;
    }

    // B must have 0 non-Nop instructions, or a single integer Cmp producing b.jarg.
    const Ins *cmp = nullptr;
    bool ok = true;
    for (const Ins &i : b.ins) {
      if (i.op == Nop) continue;
      if (!cmp && i.op == Cmp && i.to == b.jarg && !isfp(i.acls)) cmp = &i;
      else { ok = false; break; }
    }
    if (!ok) continue;

    auto find_phi = [&](Ref r) -> const Phi * {
      if (r <= 0 || f.tmp[r].blk != bi || f.tmp[r].ins >= 0) return nullptr;
      for (const Phi &p : b.phi)
        if (p.to == r) return &p;
      return nullptr;
    };

    const Phi *jp = cmp ? nullptr : find_phi(b.jarg);
    const Phi *pa = cmp ? find_phi(cmp->a) : nullptr;
    const Phi *pb = cmp ? find_phi(cmp->b) : nullptr;
    if (!cmp && !jp) continue;
    if (cmp && !pa && !pb) continue;

    bool has_cand_pred = false;
    for (int32_t pi : b.pred) {
      if (pi == bi || f.blk[pi].rpo < 0) continue;
      const Blk &p = f.blk[pi];
      if (p.tab.empty() && p.eh < 0 &&
          ((p.jt == Jjmp && p.s1 == bi && p.s2 < 0) ||
           (p.jt == Jnz && (p.s1 == bi) != (p.s2 == bi)))) {
        has_cand_pred = true;
        break;
      }
    }
    if (!has_cand_pred) continue;

    if (!counted) {
      count_uses(f);
      counted = true;
    }

    if (cmp && f.tmp[cmp->to].nuse != 1) continue;

    // Every Phi of B must only be used in B's cmp/jarg or as the B-edge argument of s1/s2's Phis,
    // so bypassing B cannot violate SSA dominance for downstream uses of B's Phis.
    // For each Phi of B, check whether bypassing B to s1 and/or s2 preserves SSA dominance.
    // A Phi used only inside B (cmp/jarg) or in s1/s2's Phis on edge bi is safe for both targets.
    // A Phi whose only other uses are strictly dominated by a single-predecessor successor `other`
    // is safe when threading to `target` (the opposite successor), since `other` remains reachable
    // only through B.
    const bool s1_single = b.s1 != bi && f.blk[b.s1].pred.size() == 1 && f.blk[b.s1].pred[0] == bi;
    const bool s2_single = b.s2 != bi && f.blk[b.s2].pred.size() == 1 && f.blk[b.s2].pred[0] == bi;
    bool safe_s1 = true, safe_s2 = true;
    bool s1_must_stay_single = false, s2_must_stay_single = false;
    for (const Phi &p : b.phi) {
      int32_t allowed = 0;
      if (cmp) {
        if (cmp->a == p.to) allowed++;
        if (cmp->b == p.to) allowed++;
      } else {
        if (b.jarg == p.to) allowed++;
      }
      for (int32_t si : {b.s1, b.s2}) {
        for (const Phi &q : f.blk[si].phi)
          for (size_t k = 0; k < q.blk.size(); k++)
            if (q.blk[k] == bi && q.arg[k] == p.to) allowed++;
      }
      if (allowed == f.tmp[p.to].nuse) continue;
      if (!s1_single && !s2_single) {
        safe_s1 = safe_s2 = false;
        break;
      }
      bool in_s1 = s1_single, in_s2 = s2_single;
      auto check_use = [&](int32_t ublk) {
        if (in_s1 && !dom(b.s1, ublk)) in_s1 = false;
        if (in_s2 && !dom(b.s2, ublk)) in_s2 = false;
      };
      for (int32_t ui : f.order) {
        if (!in_s1 && !in_s2) break;
        const Blk &ub = f.blk[ui];
        for (const Phi &q : ub.phi)
          for (size_t k = 0; k < q.blk.size(); k++)
            if (q.arg[k] == p.to) {
              if ((ui == b.s1 || ui == b.s2) && q.blk[k] == bi) continue;
              check_use(q.blk[k]);
            }
        if (ui == bi) continue;
        for (const Ins &ins : ub.ins) {
          if (ins.op == Nop) continue;
          if (ins.a == p.to || ins.b == p.to || ((ins.op == Select || ins.op == Maskstore) && ins.aux == p.to))
            check_use(ui);
          if (ins.op == Call) {
            const CallInfo &ci = f.calls[ins.aux];
            if (ci.env == p.to) check_use(ui);
            for (const Arg &ca : ci.args)
              if (ca.r == p.to) check_use(ui);
          }
        }
        if ((ub.jt == Jnz || ub.jt == Jret || ub.jt == Jtab) && ub.jarg == p.to) check_use(ui);
      }
      if (in_s1) s1_must_stay_single = true;
      else safe_s2 = false;
      if (in_s2) s2_must_stay_single = true;
      else safe_s1 = false;
      if (!safe_s1 && !safe_s2) break;
    }
    if (!safe_s1 && !safe_s2) continue;

    auto phi_in = [](const Phi &p, int32_t pi) -> Ref {
      for (size_t k = 0; k < p.blk.size(); k++)
        if (p.blk[k] == pi) return p.arg[k];
      return 0;
    };

    std::vector<int32_t> preds = b.pred;
    for (int32_t pi : preds) {
      if (pi == bi || f.blk[pi].rpo < 0) continue;
      Blk &pb_blk = f.blk[pi];
      const bool is_jmp = pb_blk.jt == Jjmp && pb_blk.s1 == bi && pb_blk.s2 < 0 && pb_blk.tab.empty() && pb_blk.eh < 0;
      const bool is_jnz = pb_blk.jt == Jnz && (pb_blk.s1 == bi) != (pb_blk.s2 == bi) && pb_blk.tab.empty() && pb_blk.eh < 0;
      if (!is_jmp && !is_jnz) continue;

      int cond = -1;
      if (!cmp) {
        Ref v = phi_in(*jp, pi);
        if (f.isnum(v)) cond = (int32_t)f.num(v) != 0 ? 1 : 0;
      } else {
        Ref ra = pa ? phi_in(*pa, pi) : cmp->a;
        Ref rb = pb ? phi_in(*pb, pi) : cmp->b;
        if (f.isnum(ra) && f.isnum(rb)) {
          uint8_t c = cmp->acls;
          bool w = c == W;
          int64_t a = f.num(ra), bval = f.num(rb);
          int64_t sa = trunc(a, c), sb = trunc(bval, c);
          uint64_t ua = w ? (uint32_t)a : (uint64_t)a, ub = w ? (uint32_t)bval : (uint64_t)bval;
          switch (cmp->cc) {
            case CcE:  cond = ua == ub; break;
            case CcNE: cond = ua != ub; break;
            case CcGE: cond = sa >= sb; break;
            case CcG:  cond = sa > sb; break;
            case CcLE: cond = sa <= sb; break;
            case CcL:  cond = sa < sb; break;
            case CcAE: cond = ua >= ub; break;
            case CcA:  cond = ua > ub; break;
            case CcBE: cond = ua <= ub; break;
            case CcB:  cond = ua < ub; break;
            default: break;
          }
        } else if (ra > 0 && ra == rb) {
          switch (cmp->cc) {
            case CcE: case CcGE: case CcLE: case CcAE: case CcBE: cond = 1; break;
            case CcNE: case CcG: case CcL: case CcA: case CcB: cond = 0; break;
            default: break;
          }
        }
      }
      // Whether a jump from P may go to TARGET in place of B (not into the middle of a loop that P is outside of: the loop would
      // have two ways in).
      auto may = [&](int32_t target) {
        if (target == bi || target == 0 || f.blk[target].pad >= 0) return false;
        const int32_t tl = f.blk[target].loop;
        return !(tl >= 0 && target != tl && !dom(tl, pi));
      };
      // The edge from P to TARGET, with what B's edge gave its phis.
      auto enter = [&](int32_t target) {
        Blk &tb = f.blk[target];
        for (Phi &q : tb.phi) {
          Ref v = 0;
          for (size_t k = 0; k < q.blk.size(); k++)
            if (q.blk[k] == bi) { v = q.arg[k]; break; }
          if (const Phi *bp = find_phi(v)) {
            Ref r = phi_in(*bp, pi);
            // A W-phi value used in an L-phi stands for its zero-extended 32 bits (Opt::find).
            if (bp->cls == W && q.cls == L && r < 0 && f.isnum(r) && f.num(r) != (int64_t)(uint32_t)f.num(r))
              r = f.number((int64_t)(uint32_t)f.num(r));
            v = r;
          }
          q.blk.push_back(pi);
          q.arg.push_back(v);
          if (v > 0) f.tmp[v].nuse++;
        }
        tb.pred.push_back(pi);
      };
      if (cond < 0) {
        if (!is_jmp || !safe_s1 || !safe_s2 || s1_must_stay_single || s2_must_stay_single) continue;
        // The value is a comparison that P itself makes (`a == b` in one arm of a choice, and the choice is tested): P takes
        // B's branch, and the comparison is its jump, not a value that B tests again.
        const Ref v = cmp ? 0 : phi_in(*jp, pi);
        if (v <= 0 || jp->cls != W || f.tmp[v].blk != pi || f.tmp[v].ins < 0 || (size_t)f.tmp[v].ins >= pb_blk.ins.size()) continue;
        const Ins &made = pb_blk.ins[f.tmp[v].ins];
        if (made.op != Cmp || made.to != v || made.cls != W || !may(b.s1) || !may(b.s2)) continue;
        pb_blk.jt = Jnz, pb_blk.jarg = v, pb_blk.s1 = b.s1, pb_blk.s2 = b.s2;
        f.tmp[v].nuse++;
        enter(b.s1), enter(b.s2);
      } else {
        const int32_t target = cond ? b.s1 : b.s2;
        if (target == b.s1 ? !safe_s1 : !safe_s2) continue;
        if (!may(target)) continue;
        if (is_jnz && (pb_blk.s1 == target || pb_blk.s2 == target)) continue;
        if (is_jnz) {
          if (pb_blk.s1 == bi) pb_blk.s1 = target;
          else pb_blk.s2 = target;
        } else {
          pb_blk.s1 = target;
        }
        enter(target);
        if (target == b.s1 && s1_must_stay_single) safe_s2 = false;
        if (target == b.s2 && s2_must_stay_single) safe_s1 = false;
      }

      for (Phi &p : b.phi) {
        for (size_t k = 0; k < p.blk.size(); k++) {
          if (p.blk[k] == pi) {
            if (p.arg[k] > 0) f.tmp[p.arg[k]].nuse--;
            p.blk.erase(p.blk.begin() + (long)k);
            p.arg.erase(p.arg.begin() + (long)k);
            break;
          }
        }
      }
      b.pred.erase(std::remove(b.pred.begin(), b.pred.end(), pi), b.pred.end());
      any = true;
    }
  }
  return any;
}

// A block that only one block goes to, with a plain jump, is the end of that block: after jump threading the comparison of
// `a && b` is in one block and the branch on it in the next (behind a phi of one value), and the selection makes a value
// of the comparison and tests it. One block has them as a comparison and a jump.
static bool merge_blocks(Fn &f) {
  std::vector<Ref> same(f.tmp.size(), 0);
  bool any = false, renamed = false;
  for (size_t k = 0; k < f.order.size(); k++) {
    const int32_t pi = f.order[k];
    for (;;) {
      Blk &p = f.blk[pi];
      const int32_t bi = p.s1;
      if (p.jt != Jjmp || bi <= 0 || bi == pi || p.s2 >= 0 || !p.tab.empty() || p.eh >= 0) break;
      Blk &b = f.blk[bi];
      if (b.pred.size() != 1 || b.pred[0] != pi || b.pad >= 0 || b.rpo < 0) break;
      if (b.rare != p.rare || b.wide || b.zero || p.wide || p.zero) break;
      for (const Phi &q : b.phi) {
        const Ref v = q.arg.empty() ? 0 : q.arg[0];
        if (v > 0 && f.tmp[v].cls == q.cls) {
          same[q.to] = v, renamed = true;
          continue;
        }
        Ins c;
        c.op = Copy, c.cls = q.cls, c.to = q.to, c.a = v, c.loc = b.loc;
        p.ins.push_back(c);
      }
      p.ins.insert(p.ins.end(), b.ins.begin(), b.ins.end());
      p.jt = b.jt, p.jarg = b.jarg, p.loc = b.loc, p.s1 = b.s1, p.s2 = b.s2, p.tab = b.tab, p.eh = b.eh;
      p.succs([&](int32_t si) {
        Blk &t = f.blk[si];
        std::replace(t.pred.begin(), t.pred.end(), bi, pi);
        for (Phi &q : t.phi) std::replace(q.blk.begin(), q.blk.end(), bi, pi);
      });
      b.phi.clear(), b.ins.clear(), b.pred.clear(), b.tab.clear();
      b.jt = Jhlt, b.jarg = 0, b.s1 = b.s2 = b.eh = -1;
      any = true;
    }
  }
  // A block of nothing but phis that goes on to one block, which reads them in its own phis and nowhere else, is a stop on the
  // way: `a || (b && c)` joins b && c before it joins a. The blocks that come to it go on to that block themselves, and then a
  // jump can go around the test there.
  {
    bool counted = false;
    for (size_t k = 0; k < f.order.size(); k++) {
      const int32_t bi = f.order[k];
      Blk &b = f.blk[bi];
      const int32_t ti = b.s1;
      if (bi == 0 || b.jt != Jjmp || ti <= 0 || ti == bi || b.s2 >= 0 || !b.tab.empty() || b.eh >= 0 || b.pad >= 0) continue;
      if (b.phi.empty() || b.pred.size() < 2 || b.loop == bi) continue;
      Blk &t = f.blk[ti];
      if (t.phi.empty() || t.pad >= 0 || t.loop == ti) continue;
      bool ok = true;
      for (const Ins &i : b.ins) ok = ok && i.op == Nop;
      for (int32_t pi : b.pred) {
        const Blk &p = f.blk[pi];
        ok = ok && pi != bi && p.rpo >= 0 && p.tab.empty() && p.eh != bi && (p.jt == Jjmp || p.jt == Jnz) && p.s1 != ti && p.s2 != ti &&
             std::find(t.pred.begin(), t.pred.end(), pi) == t.pred.end() && std::count(b.pred.begin(), b.pred.end(), pi) == 1 &&
             (p.s1 == bi) != (p.s2 == bi);
      }
      if (!ok) continue;
      if (!counted) counted = true, count_uses(f);
      for (const Phi &q : b.phi) {
        int n = 0;
        for (const Phi &u : t.phi)
          for (size_t j = 0; j < u.blk.size(); j++) n += u.blk[j] == bi && u.arg[j] == q.to;
        ok = ok && n == (int)f.tmp[q.to].nuse && q.blk.size() == b.pred.size();
        for (const Phi &u : t.phi)
          for (size_t j = 0; j < u.blk.size(); j++)
            if (u.blk[j] == bi && u.arg[j] == q.to) ok = ok && u.cls == q.cls;
      }
      if (!ok) continue;
      for (Phi &u : t.phi) {
        Ref v = 0;
        size_t at = u.blk.size();
        for (size_t j = 0; j < u.blk.size(); j++)
          if (u.blk[j] == bi) v = u.arg[j], at = j;
        if (at == u.blk.size()) continue;
        const Phi *from = nullptr;
        for (const Phi &q : b.phi)
          if (q.to == v) from = &q;
        u.blk.erase(u.blk.begin() + (long)at), u.arg.erase(u.arg.begin() + (long)at);
        for (int32_t pi : b.pred) {
          Ref r = v;
          if (from) {
            r = 0;
            for (size_t j = 0; j < from->blk.size(); j++)
              if (from->blk[j] == pi) r = from->arg[j];
          }
          u.blk.push_back(pi), u.arg.push_back(r);
        }
      }
      t.pred.erase(std::remove(t.pred.begin(), t.pred.end(), bi), t.pred.end());
      for (int32_t pi : b.pred) {
        Blk &p = f.blk[pi];
        if (p.s1 == bi) p.s1 = ti;
        if (p.s2 == bi) p.s2 = ti;
        t.pred.push_back(pi);
      }
      b.phi.clear(), b.ins.clear(), b.pred.clear();
      b.jt = Jhlt, b.jarg = 0, b.s1 = b.s2 = -1;
      any = true;
    }
    if (counted && any) count_uses(f);
  }
  if (renamed) {
    auto to = [&](Ref &r) {
      while (r > 0 && (size_t)r < same.size() && same[r]) r = same[r];
    };
    for (Blk &b : f.blk) {
      for (Phi &q : b.phi)
        for (Ref &r : q.arg) to(r);
      for (Ins &i : b.ins) {
        if (i.op == Nop) continue;
        to(i.a), to(i.b);
        if (i.op == Select || i.op == Maskstore) to(i.aux);
        if (i.op == Call) {
          to(f.calls[i.aux].env);
          for (Arg &x : f.calls[i.aux].args) to(x.r);
        }
      }
      to(b.jarg);
    }
  }
  return any;
}

static bool has_loops(const Fn &f) {
  for (int32_t bi : f.order)
    if (f.blk[bi].loop == bi) return true;
  return false;
}

// An extension of a byte or a half whose readers look at no more bits than it keeps is its operand: in C's arithmetic of narrow types,
// (int16_t)((int16_t)(a + b) + c) has one extension more than it needs, which is two instructions of each in a loop of vectors.
// How many low bits of each temporary are read: it only grows, so phis in a circle settle.
static bool lowbits(Fn &f) {
  std::vector<uint8_t> need(f.tmp.size(), 0);
  bool ch = false;
  auto want = [&](Ref r, int n) {
    if (r > 0 && need[r] < n) need[r] = (uint8_t)n, ch = true;
  };
  auto width = [](const Ins &i) { return i.size * 8; };
  do {
    ch = false;
    for (size_t k = f.order.size(); k-- > 0;) {
      Blk &b = f.blk[f.order[k]];
      want(b.jarg, 64);
      for (size_t j = b.ins.size(); j-- > 0;) {
        const Ins &i = b.ins[j];
        if (i.op == Nop) continue;
        const int d = i.to > 0 ? need[i.to] : 64;
        switch (i.op) {
          case Add: case Sub: case Neg: case Mul: case And: case Or: case Xor: case Copy: want(i.a, d), want(i.b, d); break;
          case Shl: want(i.a, d), want(i.b, 64); break;
          case Ext: want(i.a, std::min(d, width(i))); break;
          case Store: want(i.a, width(i)), want(i.b, 64); break;
          case Select: want(i.a, d), want(i.b, d), want(i.aux, 64); break;
          case Call: {
            const CallInfo &c = f.calls[i.aux];
            want(i.a, 64), want(c.env, 64);
            for (const Arg &x : c.args) want(x.r, 64);
            break;
          }
          case Maskstore: want(i.a, 64), want(i.b, 64), want(i.aux, 64); break;
          default: want(i.a, 64), want(i.b, 64); break;
        }
      }
      for (const Phi &p : b.phi)
        for (Ref r : p.arg) want(r, need[p.to]);
    }
  } while (ch);
  std::vector<Ref> same(f.tmp.size(), 0);
  bool any = false;
  for (int32_t bi : f.order)
    for (Ins &i : f.blk[bi].ins)
      if (i.op == Ext && i.size <= 2 && i.to > 0 && i.a > 0 && need[i.to] && need[i.to] <= width(i) && f.tmp[i.a].cls == i.cls) {
        same[i.to] = i.a;
        i = Ins();
        any = true;
      }
  if (!any) return false;
  auto to = [&](Ref &r) {
    while (r > 0 && (size_t)r < same.size() && same[r]) r = same[r];
  };
  for (int32_t bi : f.order) {
    Blk &b = f.blk[bi];
    for (Phi &p : b.phi)
      for (Ref &r : p.arg) to(r);
    for (Ins &i : b.ins) {
      if (i.op == Nop) continue;
      to(i.a), to(i.b);
      if (i.op == Select || i.op == Maskstore) to(i.aux);
      if (i.op == Call) {
        to(f.calls[i.aux].env);
        for (Arg &x : f.calls[i.aux].args) to(x.r);
      }
    }
    to(b.jarg);
  }
  return true;
}

// A check `x >= N, unsigned` of an index or a shift count goes where x is shown to be one of 0..N-1: by the test of its loop, a
// mask, a product with a number, or the arms of a minimum. (gvn's `went` only finds a check that was made before.) A check left in a
// loop is a second way out of it, which the vectorizer refuses. All is signed arithmetic of words, and what cannot be shown stays.
namespace {
struct Bounds {
  Fn &f;
  struct Fact {   // in the blocks that s dominates: x cc y
    Ref x, y;
    uint8_t cc;
    int32_t s;
  };
  std::vector<Fact> facts;
  std::vector<char> open;
  static constexpr int64_t None = INT64_MAX;
  static constexpr int64_t Top = INT32_MAX;

  const Ins *def(Ref r) const {
    if (r <= 0) return nullptr;
    const Tmp &t = f.tmp[r];
    return t.blk >= 0 && t.ins >= 0 ? &f.blk[t.blk].ins[t.ins] : nullptr;
  }
  const Phi *phi(Ref r) const {
    if (r <= 0 || f.tmp[r].blk < 0 || f.tmp[r].ins >= 0) return nullptr;
    for (const Phi &p : f.blk[f.tmp[r].blk].phi)
      if (p.to == r) return &p;
    return nullptr;
  }
  bool dom(int32_t a, int32_t b) const { return f.blk[a].dpre <= f.blk[b].dpre && f.blk[b].dpre < f.blk[a].dpost; }
  bool num(Ref r, int64_t &v) const {
    if (r >= 0 || !f.isnum(r)) return false;
    v = (int32_t)f.num(r);
    return true;
  }
  // What a jnz of b says on the way to s (one of its two)
  bool says(int32_t b, int32_t s, Fact &out) const {
    const Blk &k = f.blk[b];
    if (k.jt != Jnz || k.s1 == k.s2 || (s != k.s1 && s != k.s2)) return false;
    const Ins *c = def(k.jarg);
    if (!c || c->op != Cmp || c->acls != W) return false;
    out = {c->a, c->b, s == k.s1 ? c->cc : (uint8_t)invert(c->cc), s};
    return true;
  }
  explicit Bounds(Fn &fn) : f(fn), open(fn.tmp.size(), 0) {
    for (int32_t b : f.order) {
      const Blk &k = f.blk[b];
      for (int32_t s : {k.s1, k.s2}) {
        Fact t;
        if (s >= 0 && f.blk[s].pred.size() == 1 && says(b, s, t)) facts.push_back(t);
      }
    }
  }
  // The most that x can be where t holds, or None
  int64_t by(const Fact &t, Ref x, int32_t at, int depth) {
    int64_t n;
    if (t.x == x) {
      if (t.cc == CcL || t.cc == CcLE) {
        const int64_t m = most(t.y, at, depth + 1);
        return m == None ? None : m - (t.cc == CcL);
      }
      if ((t.cc == CcB || t.cc == CcBE) && num(t.y, n) && n >= 0) return n - (t.cc == CcB);
    } else if (t.y == x && (t.cc == CcG || t.cc == CcGE)) {
      const int64_t m = most(t.x, at, depth + 1);
      return m == None ? None : m - (t.cc == CcG);
    }
    return None;
  }
  // x is not above this in the block at
  int64_t most(Ref x, int32_t at, int depth) {
    int64_t n, k;
    if (num(x, n)) return n;
    if (x <= 0 || depth > 8 || f.tmp[x].cls != W) return None;
    int64_t best = None;
    for (const Fact &t : facts)
      if ((t.x == x || t.y == x) && dom(t.s, at)) best = std::min(best, by(t, x, at, depth));
    if (const Ins *d = def(x)) {
      switch (d->op) {
        case Copy: best = std::min(best, most(d->a, at, depth + 1)); break;
        case And:
          for (Ref r : {d->a, d->b})
            if (num(r, k) && k >= 0) best = std::min(best, k);
          break;
        case Load: case Ext:
          if (d->size == 1) best = std::min<int64_t>(best, d->sign ? 127 : 255);
          else if (d->size == 2) best = std::min<int64_t>(best, d->sign ? 32767 : 65535);
          break;
        case Mul:
          if (num(d->b, k) && k >= 0 && natural(d->a, at, depth + 1)) {
            const int64_t a = most(d->a, at, depth + 1);
            if (a != None && a * k <= Top) best = std::min(best, a * k);
          }
          break;
        case Add:
          if (natural(d->a, at, depth + 1) && natural(d->b, at, depth + 1)) {
            const int64_t a = most(d->a, at, depth + 1), b = most(d->b, at, depth + 1);
            if (a != None && b != None && a + b <= Top) best = std::min(best, a + b);
          }
          break;
        case Shr:
          if (num(d->b, k) && (k &= 31) > 0) {
            const int64_t a = natural(d->a, at, depth + 1) ? most(d->a, at, depth + 1) : None;
            best = std::min(best, (a != None ? a : (int64_t)UINT32_MAX) >> k);
          }
          break;
        default: break;
      }
    } else if (const Phi *p = phi(x); p && !open[x]) {
      open[x] = 1;
      const int32_t here = f.tmp[x].blk;
      int64_t all = -Top - 1;
      for (size_t a = 0; a < p->arg.size(); a++) {
        int64_t m = most(p->arg[a], p->blk[a], depth + 1);
        Fact t;
        if (says(p->blk[a], here, t) && (t.x == p->arg[a] || t.y == p->arg[a])) m = std::min(m, by(t, p->arg[a], p->blk[a], depth));
        all = std::max(all, m);
      }
      open[x] = 0;
      best = std::min(best, all);
    }
    return best;
  }
  // x is not below 0 in the block at
  bool natural(Ref x, int32_t at, int depth) {
    int64_t n, k;
    if (num(x, n)) return n >= 0;
    if (x <= 0 || depth > 8 || f.tmp[x].cls != W) return false;
    if (const Ins *d = def(x)) {
      switch (d->op) {
        case Copy: return natural(d->a, at, depth + 1);
        case And: return natural(d->a, at, depth + 1) || natural(d->b, at, depth + 1);
        case Load: case Ext: return d->size < 4 && !d->sign;
        case Shr: return num(d->b, k) && (k & 31) > 0;
        case Mul: case Add: {
          if (!natural(d->a, at, depth + 1) || !natural(d->b, at, depth + 1)) return false;
          const int64_t a = most(d->a, at, depth + 1), b = most(d->b, at, depth + 1);
          return a != None && b != None && (d->op == Mul ? a * b : a + b) <= Top;
        }
        default: return false;
      }
    }
    const Phi *p = phi(x);
    if (!p || p->arg.size() != 2 || open[x]) return false;
    // a counter: it starts at 0 or above and goes up, and a test that holds where it is stepped keeps it from wrapping
    for (int a = 0; a < 2; a++) {
      const Ins *d = def(p->arg[a]);
      if (!d || d->op != Add || d->a != x || !num(d->b, k) || k <= 0) continue;
      const int32_t latch = f.tmp[p->arg[a]].blk;
      int64_t below = None;
      open[x] = 1;
      for (const Fact &t : facts)
        if ((t.x == x || t.y == x) && dom(t.s, latch)) below = std::min(below, by(t, x, latch, depth));
      const bool ok = below != None && below + k <= Top && natural(p->arg[1 - a], p->blk[1 - a], depth + 1);
      open[x] = 0;
      return ok;
    }
    return false;
  }
};
}  // namespace

static bool boundschecks(Fn &f) {
  Bounds b(f);
  bool any = false;
  for (int32_t bi : f.order) {
    Blk &k = f.blk[bi];
    if (k.jt != Jnz || k.s1 == k.s2) continue;
    const Ins *c = b.def(k.jarg);
    int64_t n;
    if (!c || c->op != Cmp || c->acls != W || c->cc != CcAE || !b.num(c->b, n) || n <= 0) continue;
    if (!b.natural(c->a, bi, 0) || b.most(c->a, bi, 0) >= n) continue;
    k.jt = Jjmp;
    k.jarg = 0;
    k.s1 = k.s2;
    k.s2 = -1;
    any = true;
  }
  return any;
}

// The count of the zero bits below the lowest bit that is set, written as the sum of the bits of ~x & (x - 1) (what a front end
// without an instruction for it makes of __builtin_ctz: 20 instructions and four constants of 64 bits): x86-64 has bsf, which gives
// it for an x that is not 0, and a select puts the width there for 0, as the sum does. The sum's own instructions are left to
// unused(): they stay where another value reads one of them.
static bool bitscans(Fn &f) {
  std::vector<const Ins *> def(f.tmp.size(), nullptr);
  bool sums = false;
  for (int32_t b : f.order)
    for (const Ins &i : f.blk[b].ins) {
      if (i.to > 0) def[i.to] = &i;
      sums = sums || (i.op == Mul && f.isnum(i.b) && (uint32_t)f.num(i.b) == 0x01010101u);
    }
  if (!sums) return false;
  // The instruction that R is, through copies; an operation OP of class C, or none.
  auto is = [&](Ref r, uint8_t op, uint8_t c) -> const Ins * {
    for (int depth = 0; r > 0 && def[r] && depth < 8; depth++) {
      const Ins *d = def[r];
      if (d->op == Copy && d->cls == c && d->a > 0 && f.tmp[d->a].cls == c) r = d->a;
      else return d->op == op && d->cls == c ? d : nullptr;
    }
    return nullptr;
  };
  auto same = [&](Ref x, Ref y) {   // (the same value, through copies)
    for (int side = 0; side < 2; side++, std::swap(x, y))
      for (int depth = 0; x > 0 && def[x] && def[x]->op == Copy && def[x]->cls == f.tmp[x].cls && depth < 8; depth++) {
        if (def[x]->a <= 0 || f.tmp[def[x]->a].cls != f.tmp[x].cls) break;
        x = def[x]->a;
      }
    return x == y;
  };
  auto con = [&](Ref r, uint64_t v, uint8_t c) { return f.isnum(r) && (c == W ? (uint32_t)f.num(r) == (uint32_t)v : (uint64_t)f.num(r) == v); };
  // x & K or K & x: x
  auto masked = [&](Ref r, uint64_t k, uint8_t c) -> Ref {
    const Ins *d = is(r, And, c);
    if (!d) return 0;
    return con(d->b, k, c) ? d->a : con(d->a, k, c) ? d->b : 0;
  };
  auto shifted = [&](Ref r, int n, uint8_t c) -> Ref {   // x >> N: x
    const Ins *d = is(r, Shr, c);
    return d && f.isnum(d->b) && f.num(d->b) == n ? d->a : 0;
  };
  // R is the count of the bits of a value: that value, or 0.
  auto bits = [&](const Ins &i) -> Ref {
    const uint8_t c = i.cls;
    const uint64_t m1 = 0x5555555555555555ull, m2 = 0x3333333333333333ull, m4 = 0x0f0f0f0f0f0f0f0full, h = 0x0101010101010101ull;
    if (i.op != Shr || (c != W && c != L) || !f.isnum(i.b) || f.num(i.b) != (c == W ? 24 : 56)) return 0;
    const Ins *mul = is(i.a, Mul, c);
    if (!mul) return 0;
    const Ref low = con(mul->b, h, c) ? mul->a : con(mul->a, h, c) ? mul->b : 0;
    const Ins *sum = is(masked(low, m4, c), Add, c);
    if (!sum) return 0;
    Ref x2 = 0;
    if (Ref y = shifted(sum->b, 4, c); y && same(y, sum->a)) x2 = sum->a;
    else if (Ref y = shifted(sum->a, 4, c); y && same(y, sum->b)) x2 = sum->b;
    const Ins *pairs = is(x2, Add, c);
    if (!pairs) return 0;
    Ref x1 = 0;
    for (int side = 0; side < 2 && !x1; side++) {
      const Ref lo = masked(side ? pairs->b : pairs->a, m2, c), hi = shifted(masked(side ? pairs->a : pairs->b, m2, c), 2, c);
      if (lo && hi && same(lo, hi)) x1 = lo;
    }
    const Ins *sub = is(x1, Sub, c);
    if (!sub) return 0;
    const Ref odd = shifted(masked(sub->b, m1, c), 1, c);
    return odd && same(odd, sub->a) ? sub->a : 0;
  };
  // V is ~x & (x - 1): x, or 0.
  auto below = [&](Ref v, uint8_t c) -> Ref {
    const Ins *d = is(v, And, c);
    if (!d) return 0;
    for (int side = 0; side < 2; side++) {
      const Ins *n = is(side ? d->b : d->a, Xor, c);
      const Ref other = side ? d->a : d->b;
      if (!n || !con(n->b, ~0ull, c)) continue;
      if (const Ins *m = is(other, Sub, c); m && con(m->b, 1, c) && same(m->a, n->a)) return n->a;
      if (const Ins *m = is(other, Add, c); m && con(m->b, ~0ull, c) && same(m->a, n->a)) return n->a;
    }
    return 0;
  };
  struct Scan { int32_t b; size_t k; Ref x; };
  std::vector<Scan> found;
  for (int32_t b : f.order)
    for (size_t k = 0; k < f.blk[b].ins.size(); k++) {
      const Ins &i = f.blk[b].ins[k];
      if (i.to <= 0) continue;
      const Ref v = bits(i);
      if (const Ref x = v ? below(v, i.cls) : 0; x > 0) found.push_back({b, k, x});
    }
  for (size_t n = found.size(); n-- > 0;) {   // (from the end: the places before one stay)
    std::vector<Ins> &v = f.blk[found[n].b].ins;
    const Ins at = v[found[n].k];
    Ins scan, zero;
    scan.op = Bsf, scan.cls = scan.acls = at.cls, scan.a = found[n].x, scan.to = f.newtmp(at.cls), scan.loc = at.loc;
    zero.op = Cmp, zero.cc = CcNE, zero.cls = W, zero.acls = at.cls, zero.a = found[n].x, zero.b = f.number(0), zero.to = f.newtmp(W), zero.loc = at.loc;
    Ins &sel = v[found[n].k];
    sel.op = Select, sel.acls = at.cls, sel.a = scan.to, sel.b = f.number(at.cls == W ? 32 : 64), sel.aux = zero.to;
    v.insert(v.begin() + (long)found[n].k, {scan, zero});
  }
  return !found.empty();
}

// A long block of vector code whose values all come first (the loads of a row's many inputs, as the arguments of an inline
// function do) keeps each of them on the stack until it is used. A value of one use in the same block is made just before
// that use instead. Only loads and pure values go later, and a load not beyond anything that may write.
static void late_values(Fn &f) {
  std::vector<int32_t> uses(f.tmp.size(), 0);
  auto use = [&](Ref r) { if (r > 0) uses[r]++; };
  for (int32_t bi : f.order) {
    Blk &b = f.blk[bi];
    for (const Phi &p : b.phi)
      for (Ref r : p.arg) use(r);
    for (const Ins &i : b.ins) {
      if (i.op == Nop) continue;
      use(i.a), use(i.b);
      if (i.op == Select || i.op == Maskstore) use(i.aux);
      if (i.op == Call) {
        use(f.calls[i.aux].env);
        for (const Arg &a : f.calls[i.aux].args) use(a.r);
      }
    }
    use(b.jarg);
  }
  std::vector<int32_t> at(f.tmp.size(), -1);   // where in the block a value that waits is made
  for (int32_t bi : f.order) {
    Blk &b = f.blk[bi];
    int n = (int)b.ins.size();
    if (n < 64 || std::none_of(b.ins.begin(), b.ins.end(), [](const Ins &i) { return i.op == Vec && (i.cls == X || i.cls == Y || i.cls == Z); })) continue;
    std::vector<uint8_t> later(n, 0);
    for (int k = 0; k < n; k++) {
      const Ins &i = b.ins[k];
      if (i.to > 0 && uses[i.to] == 1 && (i.op == Load || (Opt::pure(i.op) && i.op != Alloc))) at[i.to] = k;
    }
    for (const Ins &i : b.ins) {   // (only those an instruction of the block uses: not a phi's, not the jump's)
      if (i.op == Nop) continue;
      auto wait = [&](Ref r) { if (r > 0 && at[r] >= 0) later[at[r]] = 1; };
      wait(i.a), wait(i.b);
      if (i.op == Select || i.op == Maskstore) wait(i.aux);
    }
    std::vector<Ins> out;
    out.reserve(n);
    std::vector<std::pair<int, bool>> todo;   // (an instruction, and whether what it uses is made)
    std::vector<int> loads;                   // those that wait
    auto emit = [&](int first) {
      todo.push_back({first, false});
      while (!todo.empty()) {
        auto [k, ready] = todo.back();
        todo.pop_back();
        const Ins &i = b.ins[k];
        if (ready) {
          out.push_back(i);
          continue;
        }
        todo.push_back({k, true});
        auto need = [&](Ref r) {   // (pushed last first: a is made before b)
          if (r > 0 && at[r] >= 0 && later[at[r]] == 1) later[at[r]] = 2, todo.push_back({at[r], false});
        };
        if (i.op == Nop) continue;
        if (i.op == Select || i.op == Maskstore) need(i.aux);
        need(i.b), need(i.a);
        if (i.op == Call) {
          need(f.calls[i.aux].env);
          for (const Arg &a : f.calls[i.aux].args) need(a.r);
        }
      }
    };
    for (int k = 0; k < n; k++) {
      const Ins &i = b.ins[k];
      if (later[k]) {
        if (i.op == Load && later[k] == 1) loads.push_back(k);
        continue;
      }
      if (i.op != Nop && i.op != Load && i.op != Maskload && !Opt::pure(i.op)) {   // (may write)
        auto need = [&](Ref r) {   // what it uses first, in its place; then the loads that still wait
          if (r > 0 && at[r] >= 0 && later[at[r]] == 1) later[at[r]] = 2, emit(at[r]);
        };
        need(i.a), need(i.b);
        if (i.op == Call) {
          need(f.calls[i.aux].env);
          for (const Arg &a : f.calls[i.aux].args) need(a.r);
        }
        if (i.op == Maskstore) need(i.aux);
        for (int l : loads)
          if (later[l] == 1) later[l] = 2, emit(l);
        loads.clear();
      }
      emit(k);
    }
    for (int k = 0; k < n; k++)
      if (later[k] == 1) later[k] = 2, emit(k);
    for (const Ins &i : b.ins)
      if (i.to > 0) at[i.to] = -1;
    b.ins = std::move(out);
  }
  place(f);
}

// A structure that goes through temporaries on its way (a result that is built in one object, copied to the one the function
// returns, and copied again to the caller's): a copy out of an object that was just copied whole from another reads that other
// one, and so does a return. The copies between are then stores that nothing reads (unread). Inside a block, and until the next
// instruction that may write memory; the first object is one of the frame, so nothing that is written can be it, and the others
// are other objects of the frame.
static bool forward_copies(Fn &f) {
  std::vector<Ref> root(f.tmp.size(), 0);
  std::vector<int64_t> size(f.tmp.size(), 0);   // of an object of the frame, at its own name
  bool blits = false;
  for (int32_t b : f.order)
    for (const Ins &i : f.blk[b].ins) {
      if (i.op == Alloc && i.to > 0 && f.isnum(i.a)) root[i.to] = i.to, size[i.to] = f.num(i.a);
      else if (i.op == Copy && i.to > 0 && i.a > 0) root[i.to] = root[i.a];
      blits = blits || i.op == Blit;
    }
  if (!blits) return false;
  struct Same { Ref to, from; int64_t n; };   // the N bytes at TO are those at FROM
  std::vector<Same> now;
  bool any = false;
  auto from = [&](Ref r, int64_t n) -> Ref {
    for (const Same &x : now)
      if (x.to == r && n <= x.n) return x.from;
    return 0;
  };
  for (int32_t bi : f.order) {
    Blk &b = f.blk[bi];
    now.clear();
    for (Ins &i : b.ins) {
      switch (i.op) {
        case Blit: {
          const Ref src = i.a > 0 ? from(i.a, i.aux) : 0;
          if (src && i.b > 0 && root[i.b] && root[i.b] != root[src]) i.a = src, any = true;
          now.clear();
          // (to an object of the frame at its start, from another one)
          if (i.a > 0 && i.b > 0 && root[i.a] && root[i.b] == i.b && root[i.a] != i.b) now.push_back({i.b, i.a, i.aux});
          break;
        }
        case Store: case Maskstore: case Call: case Xadd: case Cmpxchg0: case Cmpxchg1: case Vastart: case Vload: now.clear(); break;
        default: break;
      }
    }
    if (b.jt == Jret && b.jarg > 0 && f.rettype >= 0 && root[b.jarg] == b.jarg)
      if (const Ref src = from(b.jarg, size[b.jarg])) b.jarg = src, any = true;
  }
  return any;
}

// Fold conditional branches whose condition became a constant after jump threading / block merging.
static bool fold_const_jnz(Fn &f) {
  bool any = false;
  auto const_val = [&](Ref r, int64_t &v) -> bool {
    for (int hop = 0; hop < 4; hop++) {
      if (r < 0) {
        if (!f.isnum(r)) return false;
        v = f.num(r);
        return true;
      }
      if (r == 0) return false;
      const Tmp &t = f.tmp[r];
      if (t.blk < 0) return false;
      const Blk &db = f.blk[t.blk];
      if (t.ins < 0) {
        bool stepped = false;
        for (const Phi &p : db.phi) {
          if (p.to != r) continue;
          if (p.arg.empty()) return false;
          if (p.arg.size() == 1) {
            r = p.arg[0];
            stepped = true;
            break;
          }
          int64_t first = 0;
          if (!f.isnum(p.arg[0])) return false;
          first = f.num(p.arg[0]);
          for (size_t k = 1; k < p.arg.size(); k++)
            if (!f.isnum(p.arg[k]) || f.num(p.arg[k]) != first) return false;
          v = first;
          return true;
        }
        if (stepped) continue;
        return false;
      }
      if ((size_t)t.ins >= db.ins.size()) return false;
      const Ins &di = db.ins[t.ins];
      if (di.op == Copy && di.to == r) {
        r = di.a;
        continue;
      }
      return false;
    }
    return false;
  };
  for (int32_t bi : f.order) {
    Blk &b = f.blk[bi];
    if (b.jt != Jnz || b.s1 < 0 || b.s2 < 0 || b.eh >= 0) continue;
    int64_t v = 0;
    if (b.s1 == b.s2) {
      b.jt = Jjmp;
      b.jarg = 0;
      b.s2 = -1;
      any = true;
      continue;
    }
    if (!const_val(b.jarg, v)) continue;
    const int32_t target = (int32_t)v != 0 ? b.s1 : b.s2;
    b.jt = Jjmp;
    b.jarg = 0;
    b.s1 = target;
    b.s2 = -1;
    any = true;
  }
  return any;
}

// Sink pure instructions that are only used in a single-predecessor successor of their defining block
// (never sinking into deeper loops or across landing pads).
static bool sink_pure(Fn &f) {
  bool any = false;
  auto is_sinkable = [](uint8_t op) {
    switch (op) {
      case Add: case Sub: case Neg: case Mul: case And: case Or: case Xor:
      case Sar: case Shr: case Shl: case Ext: case Exts: case Truncd:
      case Sitof: case Uitof: case Cast: case Copy: case Cmp: case Select:
        return true;
      default:
        return false;
    }
  };
  for (int pass = 0; pass < 2; pass++) {
    std::vector<int32_t> ublk(f.tmp.size(), -1);   // -1: unused, >=0: unique use block, -2: multiple/phi
    auto note = [&](Ref r, int32_t bi) {
      if (r <= 0) return;
      if (ublk[r] == -1) ublk[r] = bi;
      else if (ublk[r] != bi) ublk[r] = -2;
    };
    for (int32_t bi : f.order) {
      const Blk &b = f.blk[bi];
      for (const Phi &p : b.phi)
        for (Ref r : p.arg)
          if (r > 0) ublk[r] = -2;
      for (const Ins &i : b.ins) {
        if (i.op == Nop) continue;
        note(i.a, bi);
        note(i.b, bi);
        if (i.op == Select || i.op == Maskstore) note(i.aux, bi);
        if (i.op == Call) {
          note(f.calls[i.aux].env, bi);
          for (const Arg &a : f.calls[i.aux].args) note(a.r, bi);
        }
      }
      if (b.jt == Jnz || b.jt == Jret || b.jt == Jtab) note(b.jarg, bi);
    }
    bool moved = false;
    for (size_t oi = f.order.size(); oi-- > 0;) {
      const int32_t bi = f.order[oi];
      Blk &b = f.blk[bi];
      if (b.jt != Jnz || b.s1 < 0 || b.s2 < 0 || b.s1 == b.s2 || b.eh >= 0 || b.wide) continue;
      auto can_sink_to = [&](int32_t s) {
        const Blk &sb = f.blk[s];
        return sb.rpo >= 0 && sb.pred.size() == 1 && sb.pred[0] == bi && sb.pad < 0 && sb.depth <= b.depth && !sb.wide;
      };
      const bool ok1 = can_sink_to(b.s1), ok2 = can_sink_to(b.s2);
      if (!ok1 && !ok2) continue;
      std::vector<Ins> to1, to2;
      for (size_t k = b.ins.size(); k-- > 0;) {
        Ins &i = b.ins[k];
        if (!is_sinkable(i.op) || i.to <= 0 || i.cls == Y || i.cls == Z) continue;
        const int32_t t = ublk[i.to];
        if (t == b.s1 && ok1) {
          to1.push_back(i);
          i.op = Nop;
          i.to = 0;
          moved = any = true;
        } else if (t == b.s2 && ok2) {
          to2.push_back(i);
          i.op = Nop;
          i.to = 0;
          moved = any = true;
        }
      }
      if (!to1.empty()) {
        std::reverse(to1.begin(), to1.end());
        Blk &s = f.blk[b.s1];
        s.ins.insert(s.ins.begin(), to1.begin(), to1.end());
      }
      if (!to2.empty()) {
        std::reverse(to2.begin(), to2.end());
        Blk &s = f.blk[b.s2];
        s.ins.insert(s.ins.begin(), to2.begin(), to2.end());
      }
    }
    if (!moved) break;
    place(f);
  }
  return any;
}

// Partial redundancy elimination: a pure scalar computation made in every predecessor of a join, whose operands all
// dominate the join and whose results are used only in the join or blocks it dominates, is made once at the top of
// the join instead. GVN already removes a computation repeated along one path; this removes the one repeated along
// the paths to a join, where neither predecessor dominates the other.
static bool pre(Fn &f) {
  auto dom = [&](int32_t a, int32_t b) { return f.blk[a].dpre <= f.blk[b].dpre && f.blk[b].dpre < f.blk[a].dpost; };
  auto domref = [&](Ref r, int32_t b) { return r <= 0 || (f.tmp[r].blk >= 0 && dom(f.tmp[r].blk, b)); };
  auto movable = [](const Ins &i) {
    if (i.to <= 0 || i.cls > D) return false;
    switch (i.op) {
      case Nop: case Load: case Vload: case Store: case Call: case Vastart: case Ehptr: case Ehsel:
      case Callhi: case Rethi: case Blit: case Xadd: case Cmpxchg0: case Cmpxchg1:
      case Maskload: case Maskstore: case Alloc: case Tlv: case Vec: return false;
      default: return true;
    }
  };
  auto key = [](const Ins &i) {
    return std::tuple<uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, Ref, Ref, Ref>{
      i.op, i.cls, i.cc, i.acls, i.size, i.sign, i.a, i.b, i.op == Select ? (Ref)i.aux : 0};
  };
  bool any = false;
  for (int32_t bi : f.order) {
    Blk &b = f.blk[bi];
    if (b.eh >= 0 || b.pad >= 0 || b.pred.size() < 2) continue;
    // One expression at a time, re-scanning after each insertion: the uses being replaced change the picture.
    for (;;) {
      std::map<std::tuple<uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, Ref, Ref, Ref>,
               std::vector<std::pair<int32_t, size_t>>> seen;
      for (int32_t p : b.pred) {
        if (p == bi) continue;
        std::map<std::tuple<uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, Ref, Ref, Ref>, size_t> last;
        for (size_t k = 0; k < f.blk[p].ins.size(); k++)
          if (movable(f.blk[p].ins[k])) last[key(f.blk[p].ins[k])] = k;
        for (auto &[k, at] : last) seen[k].push_back({p, at});
      }
      bool done = false;
      for (auto &[k, defs] : seen) {
        if (defs.size() != b.pred.size() || !std::all_of(defs.begin(), defs.end(), [&](auto &d) { return d.first != bi; })) continue;
        const Ins &proto = f.blk[defs[0].first].ins[defs[0].second];
        if (!domref(proto.a, bi) || !domref(proto.b, bi) ||
            (proto.op == Select && !domref((Ref)proto.aux, bi))) continue;
        // A use may be replaced only in the join or a block it dominates. A phi in the join whose every
        // arg is one of the defs is the expression itself: drop the phi and use the inserted value instead
        // (a phi is evaluated on entry, before the inserted instruction, so its args may not be replaced).
        // Any other phi arg, and any other use outside the join's dominance, bails.
        std::vector<Ref> deftos;
        for (auto &[p, at] : defs) deftos.push_back(f.blk[p].ins[at].to);
        auto isdef = [&](Ref r) { return std::any_of(deftos.begin(), deftos.end(), [&](Ref d) { return d == r; }); };
        std::vector<size_t> drop;
        for (size_t k = 0; k < b.phi.size(); k++)
          if (!b.phi[k].arg.empty() && std::all_of(b.phi[k].arg.begin(), b.phi[k].arg.end(), isdef)) drop.push_back(k);
        auto isdrop = [&](Ref r) { return std::any_of(drop.begin(), drop.end(), [&](size_t k) { return b.phi[k].to == r; }); };
        bool ok = true;
        for (int32_t u : f.order) {
          Blk &ub = f.blk[u];
          for (size_t k = 0; k < ub.phi.size(); k++)
            for (Ref a : ub.phi[k].arg)
              if (isdrop(a) || (isdef(a) && !(u == bi && std::any_of(drop.begin(), drop.end(), [&](size_t d) { return d == k; })))) ok = false;
          for (const Ins &i : ub.ins) {
            if ((isdef(i.a) || isdef(i.b) || (i.op == Select && isdef((Ref)i.aux)) || isdrop(i.a) || isdrop(i.b) ||
                (i.op == Call && (isdef(f.calls[i.aux].env) || isdrop(f.calls[i.aux].env) ||
                                 std::any_of(f.calls[i.aux].args.begin(), f.calls[i.aux].args.end(), [&](Arg &a) { return isdef(a.r) || isdrop(a.r); })))) &&
                u != bi && !dom(bi, u)) ok = false;
          }
          if ((isdef(ub.jarg) || isdrop(ub.jarg)) && u != bi && !dom(bi, u)) ok = false;
        }
        if (!ok) continue;
        Ins ins = proto;
        ins.to = f.newtmp(ins.cls);
        b.ins.insert(b.ins.begin(), ins);
        auto suball = [&](Ref old) {
          for (int32_t u : f.order) {
            Blk &ub = f.blk[u];
            if (u != bi && !dom(bi, u)) continue;
            auto s = [&](Ref &x) { if (x == old) x = ins.to; };
            for (Ins &i : ub.ins) {
              s(i.a); s(i.b);
              if (i.op == Select) s((Ref &)(i.aux));
              if (i.op == Call) {
                CallInfo &c = f.calls[i.aux];
                s(c.env);
                for (Arg &a : c.args) s(a.r);
              }
            }
            s(ub.jarg);
          }
        };
        std::vector<Ref> droptos;
        for (size_t k : drop) droptos.push_back(b.phi[k].to);
        for (Ref old : droptos) suball(old);
        for (size_t j = drop.size(); j-- > 0;) b.phi.erase(b.phi.begin() + drop[j]);
        for (auto &[p, at] : defs) {
          const Ref old = f.blk[p].ins[at].to;
          f.blk[p].ins[at].op = Nop;
          f.blk[p].ins[at].to = 0;
          suball(old);
        }
        place(f);
        any = done = true;
        break;
      }
      if (!done) break;
    }
  }
  return any;
}

// a * b + c into one fused instruction, rounded once: `vfmadd213sd` (Fma, aux the addend). Only where the target has
// FMA and the compile asked for contraction (-ffp-contract=fast, -mfma): a separate mul and add round twice, and the
// contraction changes the result. Run after vectorization, so a loop that vectorized keeps its vectors; the mul's
// other uses, if any, keep the mul. Only an add: a subtraction would need the addend negated first.
static bool contract_fma(Fn &f, const Options &opt) {
  if (!opt.fma || opt.arch != X64 || opt.ia32 || opt.words()) return false;
  auto def = [&](Ref r) -> const Ins * {
    if (r <= 0 || (size_t)r >= f.tmp.size() || f.tmp[r].blk < 0 || f.tmp[r].ins < 0) return nullptr;
    return &f.blk[f.tmp[r].blk].ins[(size_t)f.tmp[r].ins];
  };
  bool any = false;
  for (int32_t bi : f.order)
    for (Ins &i : f.blk[bi].ins) {
      if (i.op != Add || !isfp(i.cls)) continue;
      const Ins *m = def(i.a);
      Ref addend = i.b;
      if (!m || m->op != Mul || m->cls != i.cls) {
        m = def(i.b);
        addend = i.a;
      }
      if (!m || m->op != Mul || m->cls != i.cls) continue;
      i.op = Fma;
      i.a = m->a;
      i.b = m->b;
      i.aux = addend;
      any = true;
    }
  return any;
}

// The vector form of contract_fma: a VAdd of a VMul (float lanes only) into one VFma (vfmadd213ps/pd, rounded once),
// in a wide block only, so the instruction is VEX. The same -ffp-contract=fast gate as the scalar one.
static bool contract_vec_fma(Fn &f, const Options &opt) {
  if (!opt.fma || opt.arch != X64 || opt.ia32 || opt.words()) return false;
  auto def = [&](Ref r) -> const Ins * {
    if (r <= 0 || (size_t)r >= f.tmp.size() || f.tmp[r].blk < 0 || f.tmp[r].ins < 0) return nullptr;
    return &f.blk[f.tmp[r].blk].ins[(size_t)f.tmp[r].ins];
  };
  bool any = false;
  for (int32_t bi : f.order) {
    if (!f.blk[bi].wide) continue;
    for (Ins &i : f.blk[bi].ins) {
      if (i.op != Vec || i.cc != VAdd || (i.acls != S && i.acls != D)) continue;
      const Ins *m = def(i.a);
      Ref addend = i.b;
      if (!m || m->op != Vec || m->cc != VMul || m->acls != i.acls) {
        m = def(i.b);
        addend = i.a;
      }
      if (!m || m->op != Vec || m->cc != VMul || m->acls != i.acls) continue;
      i.cc = VFma;
      i.a = m->a;
      i.b = m->b;
      i.aux = addend;
      any = true;
    }
  }
  return any;
}

void optimize(Module &m, Fn &f) {
  {
    const auto &sizes = m.sizes ? *m.sizes : m.symsize;
    if (!sizes.empty())
      for (const Con &c : f.con)
        if (c.sym >= 0 && !c.thread) {
          const auto it = sizes.find(m.syms[(size_t)c.sym]);
          if (it != sizes.end() && it->second.second < m.known) f.symsize[c.sym] = it->second.first;
        }
  }
  const Options &opt = m.opt;
  {
    fpmath(m, f);
    forward_copies(f);
    if (opt.arch == X64 && !opt.ia32 && bitscans(f)) place(f);   // (it adds instructions: where each value is made moves)
    Opt o(f, opt.ptr(), &m);
    o.gvn();
    if (o.changed) {
      prune_edges(f);
      repair(f);
    }
  }
  if (f.order.size() > 3 && thread_known(f)) {
    prune_edges(f);
    repair(f);
  }
  if (opt.arch == X64 && !opt.ia32 && !opt.nofp && vector_tests(f)) place(f);
  {
    Opt o(f, opt.ptr(), &m);
    if (!opt.csky && !opt.nomul) o.divisions(opt);   // (which has an instruction for them and none for the high half of a product)
    o.rep.resize(f.tmp.size(), 0);
    o.sink();
    o.partial = true;
    o.gvn();
    o.unread();
    o.overwritten();
    const bool blocks = o.delay();
    if (o.changed) {
      prune_edges(f);
      repair(f);
    }
    if (blocks) place(f);
  }
  if (lowbits(f)) {
    repair(f);
    Opt o(f, opt.ptr(), &m);
    o.gvn();
    if (o.changed) {
      prune_edges(f);
      repair(f);
    }
  }
  place(f);
  if (boundschecks(f)) {
    prune_edges(f);
    repair(f);
    Opt o(f, opt.ptr(), &m);
    o.gvn();
    if (o.changed) {
      prune_edges(f);
      repair(f);
    }
    place(f);
  }
  if (f.order.size() > 2 && forward_joins(f)) {
    prune_edges(f);
    repair(f);
    place(f);
  }
  if (f.order.size() > 1 && pre(f)) place(f);
  if (f.order.size() > 1) sink_pure(f);
  // (a merged block may be one that a jump can go around: `a || (b && c)` is two phis, one behind the other)
  for (int round = 0; round < 5; round++) {
    bool ch = false;
    if (f.order.size() > 2 && jumpthread(f, opt)) {
      prune_edges(f);
      repair(f);
      place(f);
      ch = true;
    }
    if (f.order.size() > 1 && merge_blocks(f)) {
      repair(f);
      place(f);
      count_uses(f);
      ch = true;
    }
    if (fold_const_jnz(f)) {
      prune_edges(f);
      repair(f);
      place(f);
      count_uses(f);
      ch = true;
    }
    if (!ch) break;
  }
  if (f.order.size() > 1) sink_pure(f);
  bool loops = has_loops(f);
  if (loops) {
    hoist(f);
    if (reduce(f)) {
      {   // (the first values are sums and products like others: the same ones are one, by 8 is a shift)
        Opt o(f, opt.ptr());
        o.gvn();
        if (o.changed) {
          prune_edges(f);
          repair(f);
        }
      }
      place(f);
      hoist(f);   // (and may be made before the loop around)
      loops = has_loops(f);
    }
  }
  if (f.order.size() > 1 && ifconvert(f, opt.arch != R64 && (!opt.words() || opt.mips), opt.arch == X64 && !opt.ia32 && !opt.nofp)) {
    repair(f);
    {
      Opt o(f, opt.ptr());
      o.gvn();
      if (o.changed) {
        prune_edges(f);
        repair(f);
      }
    }
    place(f);
    loops = has_loops(f);
  }
  if (loops && opt.vec && !opt.nofp && heads(f)) {
    repair(f);
    place(f);
    loops = has_loops(f);
  }
  bool vec = false;
  Options vopt = opt;
  if (opt.dispatch) vopt.avxsym = m.sym(opt.arch == R64 ? "__pathb_rvv" : "__pathb_avx2");   // (this module's: a thread of the compiler has its own)
  if (loops && profitable(opt, {16, 120, 1}) && vectorize(f, vopt)) {
    repair(f);
    place(f);
    vec = true;
    loops = has_loops(f);
  }
  Options sopt = opt;
  if (opt.dispatch && opt.arch == R64) sopt.vec = false;   // (riscv64 -Yd: straight code has no test of the flag before it)
  if (opt.neon) sopt.vec = false;   // (arm64: the loops only)
  if (straight(f, sopt)) {
    repair(f);
    place(f);
    vec = true;
    loops = has_loops(f);
  }
  if (vec) {
    Opt o(f, opt.ptr(), &m);
    o.gvn();
    if (o.changed) {
      prune_edges(f);
      repair(f);
      loops = has_loops(f);
    }
  }
  bool contracted = contract_fma(f, opt);
  contracted = contract_vec_fma(f, opt) || contracted;
  if (contracted) {
    Opt o(f, opt.ptr(), &m);
    o.gvn();
    if (o.changed) {
      prune_edges(f);
      repair(f);
    }
    place(f);
  }
  if (opt.arch == R64 && !opt.rv32) {
    place(f);
    Opt(f, L).widths();
  }
  if (opt.faults && NullChecks{m, f, {}}.run()) {
    prune_edges(f);
    repair(f);
    place(f);
    loops = has_loops(f);
  }
  if (loops) {
    hoist_syms(f, opt);
    if (hoist_loads(f, opt)) {
      repair(f);
      place(f);
      loops = has_loops(f);
    }
    if (loops && ivsr(f, opt)) {
      repair(f);
      place(f);
    }
  }
  bool unrolled = false;
  for (int iter = 0; iter < 16 && unroll(f, opt); iter++) {
    repair(f);
    place(f);
    unrolled = true;
  }
  if (unrolled) {
    Opt o(f, opt.ptr(), &m);
    o.gvn();
    if (o.changed) {
      prune_edges(f);
      repair(f);
    }
    place(f);
  }
  for (int iter = 0; iter < 32 && rotate_ivsr(f, opt); iter++) {
    repair(f);
    place(f);
  }
  schedule(f, opt);   // last: every transform above has run, and it only reorders within a block
  if (!f.leaf && !f.variadic && !f.ehtab) {
    bool hascall = false;
    for (int32_t bi : f.order)
      for (const Ins &i : f.blk[bi].ins)
        if (i.op == Call || i.op == Tlv || i.op == Vastart || (i.op == Alloc && bi != 0)) {   // (Tlv: Apple's thread-local data, whose address is a call's result)
          hascall = true;
          break;
        }
    if (!hascall) f.leaf = true;
  }
  if (opt.mips) merge(f, opt.ptr());
  if (opt.vec && opt.arch == X64 && !opt.ia32) late_values(f);
  frame(m, f);
  count_uses(f);
  unused(f);
}

}  // namespace cg
