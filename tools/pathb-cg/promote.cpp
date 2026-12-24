// Slots as values: the memory of an alloc whose address only loads and stores of one size use becomes a temporary, with phis where paths
// that store different values meet. (scripts/pathb-ssa-qbe.rb has done it before it writes the IL; scripts/pathb-qbe-emit.rb, which the
// front ends other than C and C++ go through, leaves each of its variables in a slot, as QBE has such a pass.)
#include <algorithm>

#include "ir.h"

namespace cg {

namespace {

struct Slot {
  Ref alloc = 0;
  uint8_t size = 0, cls = None;       // of its accesses; the class of what is stored
  bool fp = false, ext = false;       // some loads give a float; some extend
  std::vector<int32_t> def, up;       // the blocks that store to it, and those that load it before
};

struct Promote {
  Fn &f;
  std::vector<int32_t> of;            // of a temporary: its slot, or -1
  std::vector<Slot> slots;

  Slot *slot(Ref r) { return r > 0 && (size_t)r < of.size() && of[r] >= 0 ? &slots[of[r]] : nullptr; }
  void drop(Ref r) {
    if (r > 0) of[r] = -1;
  }

  void access(Ref r, uint8_t size, uint8_t c, bool store) {
    Slot *s = slot(r);
    if (!s) return;
    if (s->size && s->size != size) return drop(r);
    s->size = size;
    if (store) {
      if (s->cls != None && s->cls != c) return drop(r);
      s->cls = c;
    } else if (isfp(c)) s->fp = true;
    else if (size < 4 || (size == 4 && c == L)) s->ext = true;
  }
  // The bits of a float as an integer of its size, or the other way, are a Cast; one that also extends is left in memory.
  bool fits(Slot &s, int64_t size) {
    if (s.cls == None) s.cls = s.fp ? s.size == 4 ? S : D : s.size == 8 ? L : W;   // (nothing stores to it)
    return s.size <= size && !(isfp(s.cls) && s.ext) && !(s.fp && s.size < 4);
  }

  void find() {
    of.assign(f.tmp.size(), -1);
    for (const Ins &i : f.blk[0].ins)
      if (i.op == Alloc && f.isnum(i.a) && f.num(i.a) > 0) {
        of[i.to] = (int32_t)slots.size();
        slots.push_back({});
        slots.back().alloc = i.to;
      }
    if (slots.empty()) return;
    for (int32_t b : f.order) {
      const Blk &k = f.blk[b];
      for (const Phi &p : k.phi)
        for (Ref r : p.arg) drop(r);
      drop(k.jarg);
      for (const Ins &i : k.ins) {
        if (i.op == Nop || i.op == Alloc) continue;
        if (i.op == Load) {
          access(i.a, i.size, i.cls, false);
          continue;
        }
        drop(i.a);   // (a store of the address, too)
        if (i.op == Store) access(i.b, i.size, i.cls, true);
        else drop(i.b);
        if (i.op == Select) drop(i.aux);
        if (i.op == Call) {
          drop(f.calls[i.aux].env);
          for (const Arg &a : f.calls[i.aux].args) drop(a.r);
        }
      }
    }
    for (const Ins &i : f.blk[0].ins)
      if (i.op == Alloc)
        if (Slot *s = slot(i.to); s && !fits(*s, f.num(i.a))) drop(i.to);
  }

  void phis(std::vector<std::vector<std::pair<int32_t, size_t>>> &at) {
    size_t n = f.blk.size();
    std::vector<std::vector<int32_t>> front(n);
    for (int32_t b : f.order)
      if (f.blk[b].pred.size() > 1)
        for (int32_t p : f.blk[b].pred)
          for (int32_t r = p; r != f.blk[b].idom; r = f.blk[r].idom)
            if (front[r].empty() || front[r].back() != b) front[r].push_back(b);
    std::vector<int32_t> last(slots.size(), -1);
    for (int32_t b : f.order)
      for (const Ins &i : f.blk[b].ins) {
        if (i.op != Load && i.op != Store) continue;
        Slot *s = slot(i.op == Load ? i.a : i.b);
        if (!s) continue;
        int32_t &l = last[s - slots.data()];
        if (i.op == Store) {
          if (l != b) s->def.push_back(b), l = b;
        } else if (l != b && (s->up.empty() || s->up.back() != b)) s->up.push_back(b);
      }
    std::vector<int32_t> defs(n, -1), live(n, -1), has(n, -1), work;
    for (size_t k = 0; k < slots.size(); k++) {
      Slot &s = slots[k];
      const int32_t id = (int32_t)k;
      if (of[s.alloc] < 0 || s.up.empty()) continue;
      for (int32_t b : s.def) defs[b] = id;
      work = s.up;
      for (int32_t b : work) live[b] = id;
      while (!work.empty()) {
        int32_t b = work.back();
        work.pop_back();
        for (int32_t p : f.blk[b].pred)
          if (defs[p] != id && live[p] != id) live[p] = id, work.push_back(p);
      }
      work = s.def;
      while (!work.empty()) {
        int32_t b = work.back();
        work.pop_back();
        for (int32_t d : front[b]) {
          if (has[d] == id || live[d] != id) continue;
          has[d] = id;
          at[d].push_back({id, f.blk[d].phi.size()});
          f.blk[d].phi.push_back({f.newtmp(s.cls), s.cls, {}, {}});
          f.tmp[f.blk[d].phi.back().to].blk = d;
          if (defs[d] != id) work.push_back(d);
        }
      }
    }
  }

  void rename(const std::vector<std::vector<std::pair<int32_t, size_t>>> &at) {
    std::vector<std::vector<int32_t>> kid(f.blk.size());
    for (int32_t b : f.order)
      if (b) kid[f.blk[b].idom].push_back(b);
    std::vector<Ref> cur(slots.size(), f.number(0));   // (not stored to on this path: any value will do)
    std::vector<std::pair<int32_t, Ref>> undo;
    struct Fr { int32_t b; size_t kid, undo; };
    std::vector<Fr> st;
    auto set = [&](int32_t k, Ref v) {
      undo.push_back({k, cur[k]});
      cur[k] = v;
    };
    auto enter = [&](int32_t b) {
      st.push_back({b, 0, undo.size()});
      for (auto &[k, p] : at[b]) set(k, f.blk[b].phi[p].to);
      for (size_t n = 0; n < f.blk[b].ins.size(); n++) {
        Ins &i = f.blk[b].ins[n];
        if (i.op == Load) {
          Slot *s = slot(i.a);
          if (!s) continue;
          i.a = cur[s - slots.data()];
          i.acls = s->cls;
          if (isfp(s->cls) != isfp(i.cls)) i.op = Cast;
          else if (i.size == 8 || isfp(i.cls) || (i.size == 4 && i.cls == W)) i.op = Copy;
          else i.op = Ext;
        } else if (i.op == Store) {
          Slot *s = slot(i.b);
          if (!s) continue;
          i.op = Copy;
          i.cls = i.acls = s->cls;
          i.b = 0;
          i.to = f.newtmp(s->cls);
          f.tmp[i.to].blk = b;
          f.tmp[i.to].ins = (int32_t)n;
          set((int32_t)(s - slots.data()), i.to);
        }
      }
      f.blk[b].succs([&](int32_t s) {
        for (auto &[k, p] : at[s]) {
          Phi &ph = f.blk[s].phi[p];
          if (ph.blk.empty() || ph.blk.back() != b) ph.blk.push_back(b), ph.arg.push_back(cur[k]);
        }
      });
    };
    enter(0);
    while (!st.empty()) {
      Fr &t = st.back();
      if (t.kid < kid[t.b].size()) {
        enter(kid[t.b][t.kid++]);
        continue;
      }
      for (; undo.size() > t.undo; undo.pop_back()) cur[undo.back().first] = undo.back().second;
      st.pop_back();
    }
    for (Ins &i : f.blk[0].ins)
      if (i.op == Alloc && slot(i.to)) i.op = Nop;
  }
};

}  // namespace

void promote(Fn &f) {
  if (!f.blk[0].pred.empty()) return;
  Promote p{f, {}, {}};
  p.find();
  if (std::none_of(p.slots.begin(), p.slots.end(), [&](const Slot &s) { return p.of[s.alloc] >= 0; })) return;
  std::vector<std::vector<std::pair<int32_t, size_t>>> at(f.blk.size());   // the slots with a phi in a block, and which it is
  p.phis(at);
  p.rename(at);
}

}  // namespace cg
