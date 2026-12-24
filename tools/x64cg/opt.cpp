// The control flow graph, and the simplifications of the SSA form before the instruction selection: constants, copies, values computed
// twice, multiplications and divisions by constants, and small branches as conditional moves. (scripts/pathb-egraph.rb has done most of what
// can be done on the program's own operations; what is here is mainly what the emitter's IL adds: address arithmetic, extensions, copies.)
#include <algorithm>

#include "ir.h"

namespace x64cg {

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
      if (k != f.blk[b].pred.size()) throw Refuse{"a phi without an argument for each predecessor"};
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
    b.cold = b.jt == Jhlt || (b.jt == Jjmp && f.blk[b.s1].cold);
  }
  for (int32_t b : f.order) {   // and those that only an exception leads to
    bool c = b != 0;
    for (int32_t p : f.blk[b].pred) c = c && f.blk[p].cold;
    if (c || f.blk[b].pad >= 0) f.blk[b].cold = true;
  }
  walk(true);
}

// Phis for the temporaries that the IL defines more than once (the emitter's has none; hand-written IL does). One at each join where the
// value is live: the optimizer takes the needless ones out.
void make_ssa(Fn &f) {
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
      } else if (i.op == Select) {
        u(i.aux);
      }
    }
    u(k.jarg);
  }
}

namespace {

int64_t trunc(int64_t v, uint8_t c) { return c == W ? (int64_t)(int32_t)v : v; }

struct Opt {
  Fn &f;
  std::vector<Ref> rep;   // what a temporary is replaced by (0: itself)
  explicit Opt(Fn &fn) : f(fn), rep(fn.tmp.size(), 0) {}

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
  static uint8_t uclass(const Ins &i, bool second) {
    switch (i.op) {
      case Store: return second || i.size == 8 ? L : W;
      case Load: case Blit: case Xadd: case Cmpxchg0: case Cmpxchg1: return second ? i.cls : L;
      case Ext: return W;
      case Sar: case Shr: case Shl: return second ? W : i.cls;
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
      case Add: case Sub: case Mul: case Neg: case Sar: case Shl: case Div: case Rem: case Udiv: case Urem: case Xadd: break;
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
    if (i.op == Copy) {
      // (a w copy of an l value is the l value: a use of class w reads its low half)
      if (i.a > 0 && isfp(f.tmp[i.a].cls) != isfp(i.cls)) return 0;
      return i.a;
    }
    bool na = f.isnum(i.a), nb = f.isnum(i.b);
    if (na && (nb || i.op == Neg || i.op == Ext)) {
      int64_t v;
      if (eval(i, f.num(i.a), nb ? f.num(i.b) : 0, &v)) return f.number(v);
    }
    if (i.op != Cmp && i.op != Ext && isfp(i.cls)) return 0;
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
        return 0;
      case And: {
        if (!nb) return i.a == i.b ? width(i, i.a) : 0;
        if (k == 0) return f.number(0);
        uint64_t m = i.cls == W ? 0xffffffffull : ~0ull;
        if ((bits(i.a) & m & ~(uint64_t)k) == 0) return width(i, i.a);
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
      case Div:
        if (nb && k == 1) return width(i, i.a);
        return 0;
      case Ext: {
        uint64_t x = bits(i.a), m = (1ull << (8 * i.size)) - 1;
        if (i.size == 4 && i.cls == W) return width(i, i.a);
        if (i.sign ? (x & ~(m >> 1)) == 0 : (x & ~m) == 0) return i.a;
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
        if (i.cc == CcB && k == 0) return f.number(0);
        if (i.cc == CcAE && k == 0) return f.number(1);
        if (i.cc == CcA && k == 0) i.cc = CcNE;
        if (i.cc == CcBE && k == 0) i.cc = CcE;
        if (i.cc == CcB && k == 1) i.cc = CcE, i.b = f.number(k = 0);
        if (i.cc == CcAE && k == 1) i.cc = CcNE, i.b = f.number(k = 0);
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
    int32_t next;
  };
  std::vector<Ent> ents;
  std::vector<int32_t> table;

  void gvn() {
    table.assign(1024, -1);
    for (int32_t bi : f.order) {
      Blk &b = f.blk[bi];
      for (Phi &p : b.phi) {
        Ref one = 0;
        bool same = true;
        for (Ref &r : p.arg) {
          r = find(r, p.cls);
          if (r == p.to) continue;
          if (one == 0) one = r;
          else if (one != r) same = false;
        }
        // (an argument along a back edge may be replaced later, which only leaves a phi that is not needed)
        if (same && one && (one < 0 || f.tmp[one].blk != bi || f.tmp[one].ins < 0) && dominates(one, bi)) rep[p.to] = one;
      }
      b.phi.erase(std::remove_if(b.phi.begin(), b.phi.end(), [&](Phi &p) { return rep[p.to] != 0; }), b.phi.end());
      for (size_t k = 0; k < b.ins.size(); k++) {
        Ins &i = b.ins[k];
        i.a = find(i.a, uclass(i, false));
        i.b = find(i.b, uclass(i, true));
        if (i.op == Call) {
          CallInfo &c = f.calls[i.aux];
          c.env = find(c.env);
          for (Arg &a : c.args) a.r = find(a.r, a.type >= 0 ? (uint8_t)L : a.cls);
          continue;
        }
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
        for (int32_t e = table[slot(key, i.a, i.b)]; e >= 0; e = ents[e].next) {
          Ent &x = ents[e];
          if (x.key == key && x.a == i.a && x.b == i.b && dominates(x.to, bi)) {
            rep[i.to] = x.to;
            i.op = Nop;
            hit = true;
            break;
          }
        }
        if (hit) continue;
        ents.push_back({key, i.a, i.b, i.to, -1});
        link((int32_t)ents.size() - 1);
      }
      if (b.jarg) {
        b.jarg = find(b.jarg, b.jt == Jret && f.rettype < 0 ? f.ret : (uint8_t)W);
        if (b.jt == Jnz) {
          // jnz of a comparison with 0
          if (f.isnum(b.jarg)) {
            int32_t s = (int32_t)f.num(b.jarg) != 0 ? b.s1 : b.s2, o = s == b.s1 ? b.s2 : b.s1;
            b.jt = Jjmp;
            b.s1 = s;
            b.s2 = -1;
            b.jarg = 0;
            changed = changed || o != s;
          } else if (b.s1 == b.s2) {
            b.jt = Jjmp;
            b.s2 = -1;
            b.jarg = 0;
          }
        }
      }
    }
    // the arguments along back edges, and of blocks reached by a jump that is now decided
    for (int32_t bi : f.order)
      for (Phi &p : f.blk[bi].phi)
        for (Ref &r : p.arg) r = find(r, p.cls);
  }
  bool changed = false;
  static bool pure(uint8_t op) {
    switch (op) {
      case Nop: case Load: case Store: case Call: case Vastart: case Ehptr: case Ehsel: case Blit: case Xadd: case Cmpxchg0: case Cmpxchg1: return false;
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
  void divisions() {
    for (int32_t bi : f.order) {
      std::vector<Ins> out;
      Blk &b = f.blk[bi];
      bool any = false;
      for (Ins &i : b.ins)
        if (i.op >= Div && i.op <= Urem && !isfp(i.cls) && f.isnum(i.b)) any = true;
      if (!any) continue;
      for (Ins &i : b.ins) {
        loc = i.loc;
        if (!(i.op >= Div && i.op <= Urem) || isfp(i.cls) || !f.isnum(i.b) || !divide(i, out)) out.push_back(i);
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
  bool divide(const Ins &i, std::vector<Ins> &out) {
    bool w = i.cls == W, sg = i.op == Div || i.op == Rem, rem = i.op == Rem || i.op == Urem;
    int n = w ? 32 : 64, sh;
    int64_t d = trunc(f.num(i.b), i.cls);
    uint64_t ud = w ? (uint32_t)d : (uint64_t)d;
    if (ud < 2 || (sg && d < 2)) return false;   // (0, 1, -1 and negative divisors)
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
      if (w) {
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
        Ref h = put(out, Mulh, L, x, f.number((int64_t)M));
        out.back().sign = true;
        if ((int64_t)M < 0) h = put(out, Add, L, h, x);
        if (s) h = put(out, Sar, L, h, f.number(s));
        Ref t = put(out, Shr, L, x, f.number(63));
        q = put(out, Add, L, h, t, qto);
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
      if (w) {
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
        Ref h = put(out, Mulh, L, x, f.number((int64_t)M));
        out.back().sign = false;
        q = put(out, Shr, L, h, f.number(s), qto);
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
    Ref xl = ext(out, x, false);
    Ref h = put(out, Mul, L, xl, f.number((int64_t)M));
    h = put(out, Shr, L, h, f.number(32));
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
};

// Removes the arguments of phis for edges that went.
void repair(Fn &f) {
  build_cfg(f);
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

void optimize(Fn &f) {
  {
    Opt o(f);
    o.gvn();
    if (o.changed) {
      prune_edges(f);
      repair(f);
    }
  }
  {
    Opt o(f);
    o.divisions();
    o.rep.resize(f.tmp.size(), 0);
    o.gvn();
    if (o.changed) {
      prune_edges(f);
      repair(f);
    }
  }
  count_uses(f);
}

}  // namespace x64cg
