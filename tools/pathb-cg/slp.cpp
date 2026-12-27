// Straight-line code as vectors: stores to elements side by side (four of 4 bytes, two of 8), whose values are made by the same operations of
// loads side by side, constants, or one value for all, become a load, the operations and a store of 16 bytes.
//
// All of a group is done where its last store is. So nothing else between its first access and that may write, or read behind the first store. A
// load that is behind one of the stores must not read what that wrote: where the addresses do not show it, a comparison chooses between the
// vectors and the scalar code, which stays:
//
//   B:  what comes before, and the addresses; jnz (they do not overlap), V, S
//   V:  the vectors; jmp P
//   S:  the instructions as they were; jmp P
//   P:  the rest of the block
#include <algorithm>
#include <map>

#include "ir.h"

namespace cg {
namespace {

struct Slp {
  Fn &f;
  const Options &opt;
  const bool rvv;
  Slp(Fn &fn, const Options &o) : f(fn), opt(o), rvv(o.rvv) {}

  struct Term {            // a part of an address: times V, or V extended from 32 bits (1: without its sign, 2: with it)
    Ref v;
    int ext;
    int64_t times;
    bool operator==(const Term &o) const { return v == o.v && ext == o.ext && times == o.times; }
    bool operator<(const Term &o) const { return v != o.v ? v < o.v : ext != o.ext ? ext < o.ext : times < o.times; }
  };
  struct Wrap {            // X + c, of 32 bits, is taken for the extended X and c
    Ref x;
    bool sign;
    int64_t c;
  };
  struct Addr {
    std::vector<Term> sum;
    int64_t off = 0;
    std::vector<Wrap> wrap;
  };
  struct Mem {             // a store of the block
    size_t at;
    Addr a;
  };
  enum Kind : uint8_t { Splat, Const, Loads, Oper };
  struct Node {
    Kind k;
    std::vector<Ref> v;
    int a = -1, b = -1;
    Ref made = 0;
  };

  int32_t bi = 0;
  uint8_t e = W;           // what the lanes are
  int n = 4, size = 4;     // their number and bytes
  std::vector<Node> nodes;
  std::map<Ref, int> uses; // of the values in the group, by it
  int ops = 0, loads = 0, muls = 0;

  Ins *def(Ref r) {        // in this block
    if (r <= 0 || f.tmp[r].blk != bi || f.tmp[r].ins < 0) return nullptr;
    return &f.blk[bi].ins[(size_t)f.tmp[r].ins];
  }
  void split(Addr &a, Ref r, int64_t times, int depth) {
    if (r < 0 && f.isnum(r)) {
      a.off += f.num(r) * times;
      return;
    }
    const Ins *d = def(r);
    if (d && d->cls == L && depth < 8) {
      if (d->op == Add || d->op == Sub) return split(a, d->a, times, depth + 1), split(a, d->b, d->op == Sub ? -times : times, depth + 1);
      if (f.isnum(d->b) && (d->op == Mul || (d->op == Shl && (uint64_t)f.num(d->b) < 32))) {
        int64_t m;
        if (!__builtin_mul_overflow(times, d->op == Mul ? f.num(d->b) : (int64_t)1 << f.num(d->b), &m)) return split(a, d->a, m, depth + 1);
      }
      if (d->op == Ext && d->size == 4 && d->a > 0) {
        Ref x = d->a;
        if (const Ins *y = def(x); y && (y->op == Add || y->op == Sub) && y->cls == W && y->a > 0 && f.isnum(y->b)) {
          int64_t c = (int32_t)f.num(y->b);
          if (y->op == Sub) c = -c;
          a.off += c * times;
          x = y->a;
          a.wrap.push_back({x, d->sign, c});
        }
        return a.sum.push_back({x, d->sign ? 2 : 1, times});
      }
    }
    a.sum.push_back({r, 0, times});
  }
  Addr address(Ref r) {
    Addr a;
    split(a, r, 1, 0);
    std::sort(a.sum.begin(), a.sum.end());
    return a;
  }
  static uint8_t lane(const Ins &i) { return i.size == 8 && !isfp(i.cls) ? (uint8_t)L : i.cls; }   // of a store

  // The values V, one for each lane, as a vector; -1: they are none.
  int node(const std::vector<Ref> &v, int depth) {
    const bool one = std::all_of(v.begin(), v.end(), [&](Ref r) { return r == v[0]; });
    const bool num = std::all_of(v.begin(), v.end(), [&](Ref r) { return f.isnum(r); });
    if (nodes.size() >= 24 || depth > 8 || v[0] == 0) return -1;
    if (one || num) {
      if (!num && (v[0] < 0 || isfp(f.tmp[v[0]].cls) != isfp(e))) return -1;
      nodes.push_back({num ? Const : Splat, v});
      return (int)nodes.size() - 1;
    }
    for (Ref r : v) {
      if (!def(r) || f.tmp[r].cls != e) return -1;
      uses[r]++;
    }
    for (size_t k = 0; k < nodes.size(); k++)
      if (nodes[k].v == v) return (int)k;
    const Ins &x = *def(v[0]);
    for (Ref r : v) {
      const Ins &y = *def(r);
      if (y.op != x.op || y.cls != x.cls || y.size != x.size) return -1;
    }
    Node m{Oper, v};
    if (x.op == Load) {
      if (x.size != size) return -1;
      m.k = Loads;
      Addr a = address(x.a);
      for (int k = 1; k < n; k++) {
        Addr b = address(def(v[(size_t)k])->a);
        if (!(b.sum == a.sum) || b.off != a.off + k * size) return -1;
      }
      loads++;
      nodes.push_back(m);
      return (int)nodes.size() - 1;
    }
    bool shift = false;
    switch (x.op) {
      case Add: case Sub: case Neg: break;
      case Mul:
        if (e == L) return -1;
        muls += e == W;
        break;
      case Div:
        if (!isfp(e)) return -1;
        break;
      case And: case Or: case Xor:
        if (isfp(e)) return -1;
        break;
      case Sar: case Shl: case Shr:
        if (isfp(e) || (x.op == Sar && e == L) || !f.isnum(x.b)) return -1;
        for (Ref r : v)
          if (def(r)->b != x.b) return -1;
        shift = true;
        break;
      default: return -1;
    }
    std::vector<Ref> p, q;
    for (Ref r : v) p.push_back(def(r)->a), q.push_back(def(r)->b);
    m.a = node(p, depth + 1);
    if (m.a < 0) return -1;
    if (x.op != Neg && !shift) {
      m.b = node(q, depth + 1);
      if (m.b < 0) return -1;
    }
    ops++;
    nodes.push_back(m);
    return (int)nodes.size() - 1;
  }

  // ---- what is built

  std::vector<Ins> *to = nullptr;
  int32_t loc = 0;
  Ref put(Ins i, uint8_t cls) {
    i.cls = cls;
    i.to = f.newtmp(cls);
    i.loc = loc;
    to->push_back(i);
    return i.to;
  }
  Ref vec(uint8_t o, uint8_t c, Ref a, Ref b = 0, int32_t aux = 0) {
    Ins i;
    i.op = Vec;
    i.cc = o;
    i.acls = c;
    i.a = a;
    i.b = b;
    i.aux = aux;
    return put(i, X);
  }
  Ref op(uint8_t o, uint8_t cls, Ref a, Ref b) {
    Ins i;
    i.op = o;
    i.acls = cls;
    i.a = a;
    i.b = b;
    return put(i, cls);
  }
  Ref test(uint8_t cc, Ref a, Ref b) {
    Ins i;
    i.op = Cmp;
    i.cc = cc;
    i.acls = L;
    i.a = a;
    i.b = b;
    return put(i, W);
  }
  Ref ext(Ref a, bool sign) {
    Ins i;
    i.op = Ext;
    i.size = 4;
    i.sign = sign;
    i.a = a;
    return put(i, L);
  }
  Ref same(uint64_t v) {   // V in all lanes
    if (size == 4) v = (uint32_t)v | v << 32;
    return vec(VConst, L, f.number((int64_t)v), f.number((int64_t)v));
  }
  Ref build(int k) {
    const Node m = nodes[(size_t)k];
    if (m.made) return m.made;
    Ref r = 0;
    if (m.k == Splat) r = vec(VBcast, e, m.v[0]);
    else if (m.k == Const) {
      uint64_t w[2];
      for (size_t h = 0; h < 2; h++) w[h] = n == 2 ? (uint64_t)f.num(m.v[h]) : (uint64_t)(uint32_t)f.num(m.v[2 * h]) | (uint64_t)f.num(m.v[2 * h + 1]) << 32;
      r = vec(VConst, L, f.number((int64_t)w[0]), f.number((int64_t)w[1]));
    } else if (m.k == Loads) {
      Ins i;
      i.op = Load;
      i.size = 16;
      if (rvv) i.aux = size;
      i.a = def(m.v[0])->a;
      r = put(i, X);
    } else {
      const Ins x = *def(m.v[0]);
      Ref a = build(m.a), b = m.b >= 0 ? build(m.b) : 0;
      switch (x.op) {
        case Add: r = vec(VAdd, e, a, b); break;
        case Sub: r = vec(VSub, e, a, b); break;
        case Div: r = vec(VDiv, e, a, b); break;
        case And: r = vec(VAnd, e, a, b); break;
        case Or: r = vec(VOr, e, a, b); break;
        case Xor: r = vec(VXor, e, a, b); break;
        case Neg: r = isfp(e) ? vec(VXor, e, a, same(e == S ? 0x80000000u : 1ull << 63)) : vec(VSub, e, same(0), a); break;
        case Mul:
          if (e != W || rvv) r = vec(e == W ? VMull : VMul, e, a, b);
          else {   // (SSE2 has the products of the lanes 0 and 2)
            Ref even = vec(VMul, W, a, b), odd = vec(VMul, W, vec(VShr, L, a, 0, 32), vec(VShr, L, b, 0, 32));
            r = vec(VUnpk, W, vec(VShuf, W, even, 0, 8), vec(VShuf, W, odd, 0, 8), 4);
          }
          break;
        default: r = vec(x.op == Shl ? VShl : x.op == Shr ? VShr : VSar, e, a, 0, (int32_t)(f.num(x.b) & (8 * size - 1)));
      }
    }
    return nodes[(size_t)k].made = r;
  }
  void place(int32_t b, size_t k = 0, size_t end = SIZE_MAX) {
    std::vector<Ins> &v = f.blk[b].ins;
    for (; k < std::min(end, v.size()); k++)
      if (v[k].op != Nop && v[k].to > 0) f.tmp[v[k].to].blk = b, f.tmp[v[k].to].ins = (int32_t)k;
  }

  // The stores G, by their lanes. Returns the block that has the rest of this one, or -1: nothing was done.
  int32_t group(const std::vector<const Mem *> &g, size_t *next) {
    const std::vector<Ins> &ins = f.blk[bi].ins;
    nodes.clear(), uses.clear();
    ops = loads = muls = 0;
    std::vector<Ref> v;
    size_t lo = g[0]->at, first = lo, last = lo;
    for (const Mem *s : g) {
      v.push_back(ins[s->at].a);
      first = std::min(first, s->at), last = std::max(last, s->at);
    }
    const int root = node(v, 0);
    if (root < 0) return -1;
    std::vector<char> mine(last + 1, 0);
    for (const Mem *s : g) mine[s->at] = 1;
    for (auto &u : uses) {
      if (f.tmp[u.first].nuse != u.second) return -1;
      const size_t at = (size_t)f.tmp[u.first].ins;
      mine[at] = 1;
      if (ins[at].op == Load) lo = std::min(lo, at);
    }
    lo = std::min(lo, first);
    for (size_t k = lo; k < last; k++) {
      if (mine[k]) continue;
      switch (ins[k].op) {
        case Load:
          if (k > first) return -1;
          break;
        case Vload: case Store: case Maskload: case Maskstore: case Call: case Blit: case Xadd: case Cmpxchg0: case Cmpxchg1: case Vastart: case Alloc: case Ehptr: case Ehsel: case Tlv: case Callhi: case Rethi: return -1;
      }
    }
    // what is to be tested
    struct Apart { Ref b; bool up, down; };   // the loads at B, of which one in a higher (lower) lane is behind a store
    std::vector<Apart> apart;
    std::vector<Wrap> wrap;
    auto wraps = [&](const Addr &a) {
      for (const Wrap &w : a.wrap)
        if (std::none_of(wrap.begin(), wrap.end(), [&](const Wrap &o) { return o.x == w.x && o.sign == w.sign && o.c == w.c; })) wrap.push_back(w);
    };
    for (const Mem *s : g) wraps(s->a);
    for (const Node &m : nodes) {
      if (m.k != Loads) continue;
      Apart p{def(m.v[0])->a, false, false};
      Addr b = address(p.b);
      const bool known = b.sum == g[0]->a.sum;
      for (int k = 0; k < n; k++) {
        const Ins &l = *def(m.v[(size_t)k]);
        wraps(address(l.a));
        for (int j = 0; j < n; j++) {
          if (g[(size_t)j]->at > (size_t)f.tmp[l.to].ins) continue;
          const int64_t d = b.off + k * size - g[(size_t)j]->a.off;
          if (known && d < size && d > -size) return -1;
          p.up = p.up || k > j, p.down = p.down || k <= j;
        }
      }
      if (!known && (p.up || p.down)) apart.push_back(p);
    }
    // (of values of one X and sign, the least and the greatest say it for all)
    wrap.erase(std::remove_if(wrap.begin(), wrap.end(), [&](const Wrap &w) {
      return std::any_of(wrap.begin(), wrap.end(), [&](const Wrap &o) { return o.x == w.x && o.sign == w.sign && (w.c > 0 ? o.c > w.c : o.c < w.c); });
    }), wrap.end());
    const size_t tests = apart.size() + wrap.size();
    if (loads ? ops - muls < (n == 2 && tests ? 2 : 1) : n == 2 || tests || nodes[(size_t)root].k != Const) return -1;
    if (tests > 3) return -1;
    // Alias/wrap-checked SLP duplicates the scalar fallback (~60 B + 20 B per test);
    // gate it by the speed/size cost model (unchecked SLP shrinks code and always runs).
    int gain = std::max(6, (int)(ops * (n - 1)));
    if (tests > 0 && !profitable(opt, {gain, 60 + 20 * (int)tests, f.blk[bi].depth})) return -1;

    loc = ins[last].loc;
    std::vector<Ins> pre, vecs, old, cmp;
    to = &vecs;
    Ins s;
    s.op = Store;
    s.cls = X;
    s.size = 16;
    if (rvv) s.aux = size;
    s.a = build(root);
    s.b = ins[g[0]->at].b;
    s.loc = loc;
    vecs.push_back(s);
    if (!tests) {
      size_t start = 0;      // (only the part that has instructions of the group changes)
      while (!mine[start]) start++;
      for (size_t k = start; k <= last; k++)
        if (!mine[k]) pre.push_back(ins[k]);
      to = nullptr;
      std::vector<Ins> &all = f.blk[bi].ins;
      pre.insert(pre.end(), vecs.begin(), vecs.end());
      *next = std::max(start + pre.size(), last + 1);
      if (start + pre.size() > last + 1) {
        all.insert(all.begin() + (long)last + 1, start + pre.size() - last - 1, Ins());
        std::copy(pre.begin(), pre.end(), all.begin() + (long)start);
        place(bi, start);
      } else {
        pre.resize(last + 1 - start);
        std::copy(pre.begin(), pre.end(), all.begin() + (long)start);
        place(bi, start, last + 1);
      }
      return bi;
    }
    std::vector<Ins> rest(ins.begin() + (long)last + 1, ins.end());
    to = &cmp;
    Ref ok = 0;
    auto both = [&](Ref t) { ok = ok ? op(And, W, ok, t) : t; };
    for (const Wrap &w : wrap) both(test(CcE, ext(op(Add, W, w.x, f.number(w.c)), w.sign), op(Add, L, ext(w.x, w.sign), f.number(w.c))));
    for (const Apart &p : apart) {   // a - b is not in 1 .. 15, or -15 .. 15
      Ref d = op(Add, L, op(Sub, L, s.b, p.b), f.number(p.down ? 15 : -1));
      both(test(CcAE, d, f.number(p.down ? 31 : 15)));
    }
    to = nullptr;
    // the addresses that only the scalar code uses are made there
    std::map<Ref, int> in;
    auto take = [&](const Ins &i, int by) {
      for (Ref r : {i.a, i.b})
        if (r > 0) in[r] += by;
    };
    for (const std::vector<Ins> *v : {&vecs, &cmp})
      for (const Ins &i : *v) take(i, -(1 << 20));
    for (size_t k = last + 1; k-- > 0;) {
      const Ins &i = ins[k];
      if (!mine[k] && i.to > 0 && (i.op == Add || i.op == Sub || i.op == Mul || i.op == Shl || i.op == Ext))
        if (auto u = in.find(i.to); u != in.end() && u->second == f.tmp[i.to].nuse) mine[k] = 1;
      if (mine[k]) take(i, 1);
    }
    for (size_t k = 0; k <= last; k++) (mine[k] ? old : pre).push_back(ins[k]);
    pre.insert(pre.end(), cmp.begin(), cmp.end());
    int32_t b[3];
    for (int32_t &x : b) {
      x = (int32_t)f.blk.size();
      f.blk.emplace_back();
      f.blk[x].loc = loc;
    }
    Blk &k = f.blk[bi], &p = f.blk[b[2]];
    p.jt = k.jt, p.jarg = k.jarg, p.loc = k.loc, p.s1 = k.s1, p.s2 = k.s2, p.eh = k.eh;
    p.tab = std::move(k.tab);
    p.ins = std::move(rest);
    k.ins = std::move(pre);
    k.jt = Jnz, k.jarg = ok, k.loc = loc, k.s1 = b[0], k.s2 = b[1], k.eh = -1;
    k.tab.clear();
    f.blk[b[0]].ins = std::move(vecs), f.blk[b[1]].ins = std::move(old);
    f.blk[b[0]].jt = f.blk[b[1]].jt = Jjmp;
    f.blk[b[0]].s1 = f.blk[b[1]].s1 = b[2];
    p.succs([&](int32_t x) {
      for (Phi &h : f.blk[x].phi)
        for (int32_t &q : h.blk)
          if (q == bi) q = b[2];
    });
    place(bi);
    for (int32_t x : b) place(x);
    *next = 0;
    return b[2];
  }

  bool block(int32_t b) {
    bool any = false;
    for (size_t from = 0;;) {
      bi = b;
      std::vector<Mem> st;
      const std::vector<Ins> &ins = f.blk[bi].ins;
      size_t k = from;
      for (; k < ins.size() && st.size() < 64; k++)   // (a part of a long block at a time)
        if (const Ins &i = ins[k]; i.op == Store && i.cls < X && (i.size == 4 || i.size == 8) && (isfp(i.cls) ? i.size == (i.cls == S ? 4 : 8) : true)) st.push_back({k, address(i.b)});
      int32_t r = -1;
      // (by the last store of a group, so that what is done never lies behind what is left)
      for (size_t y = 1; y < st.size() && r < 0; y++) {
        const Ins &last = ins[st[y].at];
        e = lane(last), size = last.size, n = 16 / size;
        std::vector<const Mem *> near;
        for (size_t x = y >= 15 ? y - 15 : 0; x <= y; x++)
          if (const Ins &i = ins[st[x].at]; lane(i) == e && i.size == size && st[x].a.sum == st[y].a.sum) near.push_back(&st[x]);
        if (near.size() < (size_t)n) continue;
        for (int low = 0; low < n && r < 0; low++) {   // the lane of this one
          std::vector<const Mem *> g;
          for (int k = 0; k < n; k++)
            for (const Mem *s : near)
              if (s->a.off == st[y].a.off + (k - low) * size) {
                g.push_back(s);
                break;
              }
          if (g.size() == (size_t)n && g[(size_t)low] == &st[y]) r = group(g, &from);
        }
      }
      if (r < 0) {
        if (k >= ins.size()) return any;
        from = st[st.size() - 15].at;
        continue;
      }
      any = true;
      b = r;
    }
  }
  bool run() {
    bool has_pair = false;
    for (int32_t b : f.order) {
      if (f.blk[b].cold || f.blk[b].wide) continue;
      int nst = 0;
      for (const Ins &i : f.blk[b].ins)
        if (i.op == Store && i.cls < X && (i.size == 4 || i.size == 8) && (isfp(i.cls) ? i.size == (i.cls == S ? 4 : 8) : true))
          if (++nst >= 2) { has_pair = true; break; }
      if (has_pair) break;
    }
    if (!has_pair) return false;
    count_uses(f);
    bool any = false;
    const std::vector<int32_t> order = f.order;
    for (int32_t b : order)
      if (!f.blk[b].cold && !f.blk[b].wide) any = block(b) || any;
    return any;
  }
};

}  // namespace

bool straight(Fn &f, const Options &opt) { return opt.vec && !opt.nofp && Slp(f, opt).run(); }

}  // namespace cg
