// Slots as values: the memory of an alloc whose address, or one with a constant added, only loads and stores use becomes temporaries: one
// for each part (a field of a structure) that all accesses to it take whole, with phis where paths that store different values meet. (scripts/pathb-ssa-qbe.rb has done it before it writes the IL; scripts/pathb-qbe-emit.rb, which the
// front ends other than C and C++ go through, leaves each of its variables in a slot, as QBE has such a pass.)
#include <algorithm>

#include "ir.h"

namespace cg {

namespace {

struct Slot {   // a part of an alloc
  Ref alloc = 0;
  int64_t off = 0;
  uint8_t size = 0, cls = None;       // of its accesses; the class of what is stored
  bool bad = false;                   // it stays in memory
  bool fp = false, ext = false;       // some loads give a float; some extend
  std::vector<int32_t> def, up;       // the blocks that store to it, and those that load it before
};

struct Promote {
  Fn &f;
  const uint8_t P;                    // the class of an address
  std::vector<Ref> root;              // of a temporary that is an address in an alloc: that alloc, or 0
  std::vector<int64_t> off;           // and where in it
  std::vector<uint8_t> away;          // of an alloc: something else has its address
  std::vector<int32_t> first;         // of an alloc: its parts are slots[first] and those behind it, by offset
  std::vector<Slot> slots;

  Slot *slot(Ref r, uint8_t size) {   // the part that an access of SIZE at R is, if it is a value
    if (r <= 0 || (size_t)r >= root.size() || !root[r] || away[root[r]]) return nullptr;
    for (size_t k = (size_t)first[root[r]]; k < slots.size() && slots[k].alloc == root[r]; k++)
      if (slots[k].off == off[r]) return slots[k].bad || slots[k].size != size ? nullptr : &slots[k];
    return nullptr;
  }
  void drop(Ref r) {
    if (r > 0 && root[r]) away[root[r]] = 1;
  }

  void access(Slot &s, uint8_t c, bool store) {
    if (store) {
      if (s.cls != None && s.cls != c) s.bad = true;
      s.cls = c;
    } else if (isfp(c)) s.fp = true;
    else if (s.size < 4 || (s.size == 4 && c == L)) s.ext = true;
  }
  // The bits of a float as an integer of its size, or the other way, are a Cast; one that also extends is left in memory.
  bool fits(Slot &s, int64_t size) {
    if (s.cls == None) s.cls = s.fp ? s.size == 4 ? S : D : s.size == 8 ? L : W;   // (nothing stores to it)
    return s.off >= 0 && s.off <= size - s.size && !(isfp(s.cls) && s.ext) && !(s.fp && s.size < 4);
  }

  void find() {
    root.assign(f.tmp.size(), 0);
    off.assign(f.tmp.size(), 0);
    away.assign(f.tmp.size(), 0);
    first.assign(f.tmp.size(), 0);
    std::vector<int64_t> room(f.tmp.size(), 0);
    for (const Ins &i : f.blk[0].ins)
      if (i.op == Alloc && f.isnum(i.a) && f.num(i.a) > 0) root[i.to] = i.to, room[i.to] = f.num(i.a);
    struct Acc { Ref alloc; int64_t off; uint8_t size; };
    std::vector<Acc> acc;
    auto note = [&](Ref r, uint8_t size) {
      if (r > 0 && root[r]) acc.push_back({root[r], off[r], size});
    };
    for (int32_t b : f.order) {   // (a definition comes before its uses, but for those of phis)
      const Blk &k = f.blk[b];
      for (const Ins &i : k.ins) {
        if (i.op == Nop || i.op == Alloc) continue;
        if (i.op == Load) {
          note(i.a, i.size);
          continue;
        }
        if ((i.op == Copy || (i.op == Add && f.isnum(i.b))) && i.cls == P && i.a > 0 && root[i.a]) {
          const int64_t by = i.op != Add ? 0 : P == W ? (int32_t)f.num(i.b) : f.num(i.b);
          if (by > -(1ll << 31) && by < 1ll << 31 && off[i.a] > -(1ll << 40) && off[i.a] < 1ll << 40) {
            root[i.to] = root[i.a];
            off[i.to] = off[i.a] + by;
            continue;
          }
        }
        drop(i.a);   // (a store of the address, too)
        if (i.op == Store) note(i.b, i.size);
        else drop(i.b);
        if (i.op == Select || i.op == Maskstore) drop(i.aux);
        if (i.op == Call) {
          drop(f.calls[i.aux].env);
          for (const Arg &a : f.calls[i.aux].args) drop(a.r);
        }
      }
    }
    for (int32_t b : f.order) {
      for (const Phi &p : f.blk[b].phi)
        for (Ref r : p.arg) drop(r);
      drop(f.blk[b].jarg);
    }
    std::sort(acc.begin(), acc.end(), [](const Acc &a, const Acc &b) {
      return a.alloc != b.alloc ? a.alloc < b.alloc : a.off != b.off ? a.off < b.off : a.size < b.size;
    });
    int64_t end = 0;   // of the parts of the alloc so far
    for (const Acc &a : acc) {
      if (away[a.alloc]) continue;
      Slot *l = slots.empty() || slots.back().alloc != a.alloc ? nullptr : &slots.back();
      if (l && l->off == a.off && l->size == a.size) continue;
      const bool over = l && a.off < end;   // (parts that overlap stay in memory, all of them)
      if (over)
        for (size_t k = slots.size(); k-- > 0 && slots[k].alloc == a.alloc;)
          if (slots[k].off + slots[k].size > a.off) slots[k].bad = true;
      if (!l) first[a.alloc] = (int32_t)slots.size(), end = a.off;
      end = std::max(end, a.off + a.size);
      if (l && l->off == a.off) continue;
      slots.push_back({});
      slots.back().alloc = a.alloc;
      slots.back().off = a.off;
      slots.back().size = a.size;
      slots.back().bad = over;
    }
    for (int32_t b : f.order)
      for (const Ins &i : f.blk[b].ins)
        if (i.op == Load || i.op == Store)
          if (Slot *s = slot(i.op == Load ? i.a : i.b, i.size)) access(*s, i.cls, i.op == Store);
    for (Slot &s : slots)
      if (!s.bad && !fits(s, room[s.alloc])) s.bad = true;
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
        Slot *s = slot(i.op == Load ? i.a : i.b, i.size);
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
      if (s.bad || s.up.empty()) continue;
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

  // An alloc without a part left in memory goes, and so do the addresses in it.
  void clear() {
    std::vector<uint8_t> stay = away;
    for (const Slot &s : slots)
      if (s.bad) stay[s.alloc] = 1;
    for (int32_t b : f.order)
      for (Ins &i : f.blk[b].ins)
        if (i.to > 0 && (size_t)i.to < root.size() && root[i.to] && !stay[root[i.to]]) i.op = Nop;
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
          Slot *s = slot(i.a, i.size);
          if (!s) continue;
          i.a = cur[s - slots.data()];
          i.acls = s->cls;
          if (isfp(s->cls) != isfp(i.cls)) i.op = Cast;
          else if (i.size == 8 || isfp(i.cls) || (i.size == 4 && i.cls == W)) i.op = Copy;
          else i.op = Ext;
        } else if (i.op == Store) {
          Slot *s = slot(i.b, i.size);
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
  }
};

// A copy of as many bytes as a register takes is a load and a store, which the passes know more about: a field of one byte that a copy
// writes (the front ends' way to store one that is a structure itself) would keep its variable in memory, and all that is known of the
// structure around it would end there. (Not with registers of 32 bits: some of those machines read only aligned words.)
void copies(Fn &f) {
  auto small = [](const Ins &i) { return i.op == Blit && (i.aux == 1 || i.aux == 2 || i.aux == 4 || i.aux == 8); };
  for (int32_t b : f.order) {
    std::vector<Ins> &v = f.blk[b].ins;
    const size_t n = std::count_if(v.begin(), v.end(), small);
    if (!n) continue;
    std::vector<Ins> out;
    out.reserve(v.size() + n);
    for (const Ins &i : v) {
      if (!small(i)) {
        out.push_back(i);
        continue;
      }
      Ins l, s;
      l.op = Load;
      s.op = Store;
      l.size = s.size = (uint8_t)i.aux;
      l.cls = l.acls = s.cls = s.acls = i.aux == 8 ? L : W;
      l.loc = s.loc = i.loc;
      l.a = i.a;
      l.to = s.a = f.newtmp(l.cls);
      s.b = i.b;
      out.push_back(l);
      out.push_back(s);
    }
    v = std::move(out);
    for (size_t k = 0; k < v.size(); k++)
      if (v[k].to > 0 && v[k].op != Nop) f.tmp[v[k].to].blk = b, f.tmp[v[k].to].ins = (int32_t)k;
  }
}

}  // namespace

void promote(Fn &f, uint8_t ptr) {
  if (ptr == L) copies(f);
  if (!f.blk[0].pred.empty()) return;
  Promote p{f, ptr, {}, {}, {}, {}, {}};
  p.find();
  if (std::none_of(p.slots.begin(), p.slots.end(), [](const Slot &s) { return !s.bad; })) return;
  std::vector<std::vector<std::pair<int32_t, size_t>>> at(f.blk.size());   // the slots with a phi in a block, and which it is
  p.phis(at);
  p.rename(at);
  p.clear();
  if (std::any_of(p.slots.begin(), p.slots.end(), [](const Slot &s) { return !s.bad && s.cls == X; })) vector_zeros(f);
}

}  // namespace cg
