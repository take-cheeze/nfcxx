// Vectors of 16 bytes as values (x86-64, SSE2). The front end keeps a GNU vector in memory and calls a helper that the host's
// compiler builds for each operation on one (docs/notes/pathb-vectors.md). The helpers of the plain operations on integer lanes
// have their meaning behind their names, `__nfcxx_vh_HASH_v16OPn(d, a, b)` with the bytes of a lane for n (be/nfcxx_ir.c, ir_vh_sem): a call of one becomes two loads,
// the instruction and a store here. Then the copies between the objects, which the IL has as two loads and two stores of 8 bytes or
// as a blit, become one load and one store of 16, a byte stored 16 times becomes a broadcast, and a half that is read is taken out
// of the register. An object that has only such accesses left is a value for promote (promote.cpp), so a loop over vectors
// keeps them in registers, as with the instructions that gcc has for the same source.
//
// What is not understood stays as it was: a helper with another name is called, and an object with another access is memory.
#include <algorithm>
#include <cstring>

#include "ir.h"

namespace cg {
namespace {

enum Sem : uint8_t { SAnd, SOr, SXor, SAdd, SSub, SEq, SNe, SGt, SLt, SGe, SLe, SNot, SNeg, SNone };
const char *const SemName[] = {"and", "or", "xor", "add", "sub", "eq", "ne", "gt", "lt", "ge", "le", "not", "neg"};

struct VVal {
  const Module &m;
  Fn &f;
  std::vector<Ref> root;        // of an address in an alloc of 16 bytes: the alloc, or 0
  std::vector<int64_t> off;
  std::vector<int32_t> nuse;
  std::vector<std::pair<int32_t, int32_t>> at;   // where a temporary is made (block, instruction), or -1
  bool changed = false;

  // The operation and the bytes of a lane that a helper's name says, or SNone.
  Sem sem(Ref callee, int &lane) const {
    if (callee >= 0) return SNone;
    const Con &k = f.con[~callee];
    if (k.sym < 0 || k.v) return SNone;
    std::string_view n = m.syms[k.sym];
    if (n.size() > 2 && n[0] == '"') n = n.substr(1, n.size() - 2);
    if (!vector_helper(n)) return SNone;
    n.remove_prefix(31);   // "__nfcxx_vh_", the 16 digits of the hash, "_v16"
    for (int s = 0; s < SNone; s++) {
      const size_t l = strlen(SemName[s]);
      if (n.size() != l + 1 || n.substr(0, l) != SemName[s]) continue;
      lane = n[l] - '0';
      if (lane != 1 && lane != 2 && lane != 4 && lane != 8) return SNone;
      if (lane == 8 && s >= SEq && s <= SLe) return SNone;   // (SSE2 compares no lanes of 8 bytes)
      return (Sem)s;
    }
    return SNone;
  }

  void roots() {
    root.assign(f.tmp.size(), 0);
    off.assign(f.tmp.size(), 0);
    for (const Ins &i : f.blk[0].ins)
      if (i.op == Alloc && i.to > 0 && f.isnum(i.a) && f.num(i.a) == 16) root[i.to] = i.to;
    for (int32_t b : f.order)
      for (const Ins &i : f.blk[b].ins) {
        int64_t by = 0;
        if ((i.op == Copy || (i.op == Add && known(i.b, by))) && i.cls == L && i.to > 0 && i.a > 0 && root[i.a]) {
          const int64_t o = off[i.a] + by;
          if (o >= 0 && o < 16) root[i.to] = root[i.a], off[i.to] = o;
        }
      }
  }
  // A number, also one that the IL still computes (an index times the size of an element).
  bool known(Ref r, int64_t &v, int depth = 0) const {
    if (f.isnum(r)) return v = f.num(r), true;
    if (r <= 0 || (size_t)r >= at.size() || at[r].first < 0 || depth > 4) return false;
    const Ins &d = f.blk[at[r].first].ins[at[r].second];
    int64_t x = 0, y = 0;
    if (d.op == Ext && d.size == 4 && f.isnum(d.a)) return v = d.sign ? (int64_t)(int32_t)f.num(d.a) : (int64_t)(uint32_t)f.num(d.a), true;
    if (d.cls != L || !known(d.a, x, depth + 1)) return false;
    if (d.op == Copy) return v = x, true;
    if ((d.op != Mul && d.op != Add) || !known(d.b, y, depth + 1)) return false;
    return v = d.op == Mul ? (int64_t)((uint64_t)x * (uint64_t)y) : (int64_t)((uint64_t)x + (uint64_t)y), true;
  }
  Ref rootof(Ref r) const { return r > 0 && (size_t)r < root.size() ? root[r] : 0; }

  void survey() {
    nuse.assign(f.tmp.size(), 0);
    at.assign(f.tmp.size(), {-1, -1});
    auto u = [&](Ref r) {
      if (r > 0) nuse[r]++;
    };
    for (int32_t b : f.order) {
      const Blk &k = f.blk[b];
      for (const Phi &p : k.phi)
        for (Ref r : p.arg) u(r);
      for (size_t n = 0; n < k.ins.size(); n++) {
        const Ins &i = k.ins[n];
        if (i.op == Nop) continue;
        if (i.to > 0) at[i.to] = {b, (int32_t)n};
        u(i.a), u(i.b);
        if (i.op == Call) {
          u(f.calls[i.aux].env);
          for (const Arg &a : f.calls[i.aux].args) u(a.r);
        } else if (i.op == Select || i.op == Maskstore)
          u(i.aux);
      }
      u(k.jarg);
    }
  }
  void place(int32_t b) {
    std::vector<Ins> &v = f.blk[b].ins;
    for (size_t k = 0; k < v.size(); k++)
      if (v[k].op != Nop && v[k].to > 0) f.tmp[v[k].to].blk = b, f.tmp[v[k].to].ins = (int32_t)k;
  }

  // New instructions, which go to OUT.
  std::vector<Ins> *out = nullptr;
  int32_t loc = 0;
  Ref put(Ins i, uint8_t cls) {
    i.cls = cls;
    i.to = f.newtmp(cls);
    i.loc = loc;
    out->push_back(i);
    return i.to;
  }
  Ref vec(uint8_t o, uint8_t lane, Ref a, Ref b = 0, int32_t aux = 0, uint8_t cls = X) {
    Ins i;
    i.op = Vec;
    i.cc = o;
    i.acls = lane;
    i.a = a;
    i.b = b;
    i.aux = aux;
    return put(i, cls);
  }
  Ref load(Ref a) {
    Ins i;
    i.op = Load;
    i.size = 16;
    i.a = a;
    return put(i, X);
  }
  void store(Ref v, Ref a) {
    Ins s;
    s.op = Store;
    s.cls = X;
    s.size = 16;
    s.a = v;
    s.b = a;
    s.loc = loc;
    out->push_back(s);
  }
  Ref ones() { return vec(VConst, L, f.number(-1), f.number(-1)); }

  // Instructions in the place of others: each block's are written anew, with NEXT[k] in the place of the k-th where it has any
  // and without those that GONE names.
  template <class F> void rewrite(F fn) {
    for (int32_t b : f.order) {
      std::vector<Ins> &v = f.blk[b].ins;
      std::vector<std::vector<Ins>> next(v.size());
      std::vector<char> gone(v.size(), 0);
      if (!fn(b, next, gone)) continue;
      std::vector<Ins> w;
      w.reserve(v.size() + 8);
      for (size_t k = 0; k < v.size(); k++) {
        if (gone[k]) continue;
        if (next[k].empty()) w.push_back(v[k]);
        else w.insert(w.end(), next[k].begin(), next[k].end());
      }
      v = std::move(w);
      place(b);
      changed = true;
    }
  }

  bool calls() {
    bool any = false;
    rewrite([&](int32_t b, std::vector<std::vector<Ins>> &next, std::vector<char> &) {
      const std::vector<Ins> &v = f.blk[b].ins;
      bool here = false;
      for (size_t k = 0; k < v.size(); k++) {
        const Ins &i = v[k];
        if (i.op != Call || i.to > 0) continue;
        int lane = 0;
        const Sem s = sem(i.a, lane);
        if (s == SNone) continue;
        const CallInfo &c = f.calls[i.aux];
        const bool one = s == SNot || s == SNeg;
        if (c.env || c.variadic || c.rettype >= 0 || c.eh == EhPad || c.args.size() != (one ? 2u : 3u)) continue;
        if (std::any_of(c.args.begin(), c.args.end(), [](const Arg &a) { return a.cls != L || a.type >= 0; })) continue;
        const uint8_t e = lane == 1 ? (uint8_t)LaneB : lane == 2 ? (uint8_t)LaneH : lane == 4 ? (uint8_t)W : (uint8_t)L;
        out = &next[k], loc = i.loc;
        const Ref x = load(c.args[1].r), y = one ? 0 : load(c.args[2].r);
        Ref r = 0;
        switch (s) {
          case SAnd: r = vec(VAnd, e, x, y); break;
          case SOr: r = vec(VOr, e, x, y); break;
          case SXor: r = vec(VXor, e, x, y); break;
          case SAdd: r = vec(VAdd, e, x, y); break;
          case SSub: r = vec(VSub, e, x, y); break;
          case SEq: r = vec(VEq, e, x, y); break;
          case SNe: r = vec(VXor, e, vec(VEq, e, x, y), ones()); break;
          case SGt: r = vec(VGt, e, x, y); break;
          case SLt: r = vec(VGt, e, y, x); break;
          case SGe: r = vec(VXor, e, vec(VGt, e, y, x), ones()); break;
          case SLe: r = vec(VXor, e, vec(VGt, e, x, y), ones()); break;
          case SNot: r = vec(VXor, e, x, ones()); break;
          case SNeg: r = vec(VSub, e, vec(VConst, L, f.number(0), f.number(0)), x); break;
          default: break;
        }
        store(r, c.args[0].r);
        here = any = true;
      }
      return here;
    });
    return any;
  }

  static bool writes(const Ins &i) {
    return i.op == Store || i.op == Call || i.op == Blit || i.op == Xadd || i.op == Cmpxchg0 || i.op == Cmpxchg1 || i.op == Maskstore || i.op == Vastart;
  }
  // An address as a place and a number of bytes behind it.
  std::pair<Ref, int64_t> base(Ref r) const {
    if (rootof(r)) return {root[r], off[r]};
    if (r > 0 && at[r].first >= 0) {
      const Ins &d = f.blk[at[r].first].ins[at[r].second];
      if (d.op == Add && d.cls == L && f.isnum(d.b)) return {d.a, f.num(d.b)};
    }
    return {r, 0};
  }

  // Two loads and two stores of 8 bytes that copy 16, or a blit of 16, from or to an alloc of 16: a load and a store of 16.
  void copies() {
    survey();
    rewrite([&](int32_t b, std::vector<std::vector<Ins>> &next, std::vector<char> &gone) {
      const std::vector<Ins> &v = f.blk[b].ins;
      bool here = false;
      std::vector<char> used(v.size(), 0);
      auto word = [&](const Ins &i, uint8_t op) { return i.op == op && i.size == 8 && i.cls == L; };
      for (size_t s2 = 0; s2 < v.size(); s2++) {
        const Ins &i = v[s2];
        if (i.op == Blit && i.aux == 16 && (rootof(i.a) || rootof(i.b))) {
          out = &next[s2], loc = i.loc;
          store(load(i.a), i.b);
          here = true;
          continue;
        }
        if (!word(i, Store) || i.a <= 0) continue;
        const auto d2 = base(i.b);
        for (size_t s1 = s2; s1-- > 0;) {
          const Ins &j = v[s1];
          if (!word(j, Store) || used[s1]) {
            if (writes(j)) break;
            continue;
          }
          const auto d1 = base(j.b);
          if (d1.first != d2.first || (d1.second != d2.second + 8 && d1.second + 8 != d2.second) || j.a <= 0) break;
          const bool up = d1.second < d2.second;          // the first store is the low half
          const Ref lo = up ? j.a : i.a, hi = up ? i.a : j.a;
          if (lo == hi || nuse[lo] != 1 || nuse[hi] != 1 || at[lo].first != b || at[hi].first != b) break;
          const size_t l1 = (size_t)at[lo].second, l2 = (size_t)at[hi].second;
          if (l1 >= s1 || l2 >= s1 || !word(v[l1], Load) || !word(v[l2], Load)) break;
          const auto a1 = base(v[l1].a), a2 = base(v[l2].a);
          if (a1.first != a2.first || a1.second + 8 != a2.second) break;
          const Ref dst = up ? j.b : i.b;
          const bool slots = (rootof(v[l1].a) && off[v[l1].a] == 0) || (rootof(dst) && off[dst] == 0);
          bool clean = slots;
          for (size_t k = std::min(l1, l2); clean && k < s2; k++)
            if (k != s1 && writes(v[k])) clean = false;
          if (!clean) break;
          const size_t ld = std::max(l1, l2);
          out = &next[ld], loc = v[ld].loc;
          const Ref x = load(v[l1].a);
          gone[std::min(l1, l2)] = 1;
          out = &next[s2], loc = i.loc;
          store(x, dst);
          gone[s1] = 1;
          used[s1] = used[s2] = 1;
          here = true;
          break;
        }
      }
      return here;
    });
  }

  // The same byte stored at each of the 16 places of an alloc, with no other access of memory between: a broadcast.
  void splats() {
    rewrite([&](int32_t b, std::vector<std::vector<Ins>> &next, std::vector<char> &gone) {
      const std::vector<Ins> &v = f.blk[b].ins;
      struct Run { Ref slot, val; uint32_t mask; std::vector<size_t> at; };
      std::vector<Run> runs;
      bool here = false;
      for (size_t k = 0; k < v.size(); k++) {
        const Ins &i = v[k];
        if (i.op == Store && i.size == 1 && rootof(i.b)) {
          auto r = std::find_if(runs.begin(), runs.end(), [&](const Run &x) { return x.slot == root[i.b]; });
          if (r == runs.end()) runs.push_back({root[i.b], i.a, 0, {}}), r = runs.end() - 1;
          if (r->val != i.a || (r->mask >> off[i.b] & 1)) *r = {root[i.b], i.a, 0, {}};
          r->mask |= 1u << off[i.b];
          r->at.push_back(k);
          if (r->mask != 0xffff) continue;
          for (size_t n : r->at) gone[n] = 1;
          gone[k] = 0;
          out = &next[k], loc = i.loc;
          Ref x;
          if (f.isnum(i.a)) {
            const int64_t w = (int64_t)((uint8_t)f.num(i.a) * 0x0101010101010101ull);
            x = vec(VConst, L, f.number(w), f.number(w));
          } else {
            Ins a;
            a.op = And, a.acls = W, a.a = i.a, a.b = f.number(0xff);
            Ins e;
            e.op = Ext, e.size = 4, e.sign = false, e.acls = W, e.a = put(a, W);
            Ins p;
            p.op = Mul, p.acls = L, p.a = put(e, L), p.b = f.number(0x0101010101010101ll);
            x = vec(VBcast, L, put(p, L));
          }
          store(x, r->slot);
          runs.erase(r);
          here = true;
        } else if (i.op == Load || i.op == Vload || i.op == Maskload || writes(i))
          runs.clear();
      }
      return here;
    });
  }

  // The allocs of 16 bytes that only loads and stores of 16 use, and loads of a half: the halves are taken out of the vector.
  void halves() {
    std::vector<uint8_t> away(root.size(), 0), whole(root.size(), 0);
    auto drop = [&](Ref r) {
      if (Ref s = rootof(r)) away[s] = 1;
    };
    for (int32_t b : f.order) {
      const Blk &k = f.blk[b];
      for (const Phi &p : k.phi)
        for (Ref r : p.arg) drop(r);
      drop(k.jarg);
      for (const Ins &i : k.ins) {
        if (i.op == Nop || i.op == Alloc) continue;
        if (i.to > 0 && (size_t)i.to < root.size() && root[i.to]) continue;   // (an address in one)
        if (i.op == Load && rootof(i.a)) {
          if (i.size == 16 && i.cls == X && off[i.a] == 0) whole[root[i.a]] = 1;
          else if (!(i.size == 8 && i.cls == L && (off[i.a] == 0 || off[i.a] == 8))) drop(i.a);
          continue;
        }
        drop(i.a);
        if (i.op == Store && rootof(i.b)) {
          if (i.size == 16 && i.cls == X && off[i.b] == 0) whole[root[i.b]] = 1;
          else drop(i.b);
        } else
          drop(i.b);
        if (i.op == Select || i.op == Maskstore) drop(i.aux);
        if (i.op == Call) {
          drop(f.calls[i.aux].env);
          for (const Arg &a : f.calls[i.aux].args) drop(a.r);
        }
      }
    }
    rewrite([&](int32_t b, std::vector<std::vector<Ins>> &next, std::vector<char> &) {
      const std::vector<Ins> &v = f.blk[b].ins;
      bool here = false;
      for (size_t k = 0; k < v.size(); k++) {
        const Ins &i = v[k];
        const Ref s = i.op == Load && i.size == 8 ? rootof(i.a) : 0;
        if (!s || away[s] || !whole[s]) continue;
        out = &next[k], loc = i.loc;
        Ref x = load(s);
        if (off[i.a]) x = vec(VShuf, W, x, 0, 0xee);
        Ins l;
        l.op = Vec, l.cc = VLow, l.acls = L, l.a = x, l.cls = L, l.to = i.to, l.loc = i.loc;
        out->push_back(l);
        here = true;
      }
      return here;
    });
  }
};

}  // namespace

bool vector_helper(std::string_view name) {
  if (name.size() > 2 && name[0] == '"') name = name.substr(1, name.size() - 2);
  return name.size() > 31 && name.substr(0, 11) == "__nfcxx_vh_" && name.substr(27, 4) == "_v16";
}

bool vector_values(const Module &m, Fn &f) {
  const Options &opt = m.opt;
  if (opt.arch != X64 || opt.ia32 || opt.nofp || !f.blk[0].pred.empty()) return false;
  VVal v{m, f, {}, {}, {}, {}};
  if (!v.calls()) return false;
  v.survey();
  v.roots();
  v.copies();
  v.splats();
  v.halves();
  return true;
}

// A vector that nothing was stored to on some path (promote.cpp gives the number 0 there) is one of zeros.
void vector_zeros(Fn &f) {
  Ref zero = 0;
  auto z = [&] {
    if (zero) return zero;
    Ins i;
    i.op = Vec, i.cc = VConst, i.acls = L, i.cls = X, i.a = i.b = f.number(0);
    i.to = zero = f.newtmp(X);
    std::vector<Ins> &v = f.blk[0].ins;
    f.tmp[zero].blk = 0, f.tmp[zero].ins = (int32_t)v.size();
    v.push_back(i);
    return zero;
  };
  for (int32_t b : f.order) {
    for (Phi &p : f.blk[b].phi)
      if (p.cls == X)
        for (Ref &r : p.arg)
          if (r < 0) r = z();
    for (size_t k = 0; k < f.blk[b].ins.size(); k++) {
      Ins &i = f.blk[b].ins[k];
      if (i.op == Copy && i.cls == X && i.a < 0) {
        const Ref n = f.number(0);
        Ins &j = f.blk[b].ins[k];   // (number() may move nothing of the blocks, but the constants)
        j.op = Vec, j.cc = VConst, j.acls = L, j.a = j.b = n;
      }
    }
  }
}

}  // namespace cg
