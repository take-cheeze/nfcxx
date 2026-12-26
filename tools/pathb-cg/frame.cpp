// The memory of the allocs that is left behind the optimizer: stores to bytes that nothing reads any more go, and allocs that are in use
// at different times share one place in the frame. Both only for an alloc of the entry block whose address loads, stores, copies and
// aggregates passed or returned by value use and nothing else. (QBE's mem.c does this as well.)
#include <algorithm>

#include "ir.h"

namespace cg {
namespace {

struct Frame {
  Fn &f;
  const uint8_t P;                    // the class of an address
  struct Obj {
    Ref alloc;
    int64_t size;
    int shift = 0;                    // a bit of its masks is 1 << shift bytes
    bool away = false;                // something else has its address
    int32_t lo = INT32_MAX, hi = -1;  // the instructions (by number, in f.order) from the first to the last at which it is in use
    int32_t into = -1;                // the object whose place it takes
  };
  std::vector<Obj> obj;
  std::vector<int32_t> root;          // of a temporary that is an address in an object: which, or -1
  std::vector<int64_t> off;
  std::vector<uint64_t> in;           // the bytes of each object that are read behind the start of each block

  int32_t at(Ref r) const { return r > 0 ? root[r] : -1; }
  void within(Ref r, int64_t size) {
    if (int32_t o = at(r); o >= 0 && (off[r] < 0 || off[r] + size > obj[o].size)) obj[o].away = true;
  }
  void drop(Ref r) {
    if (int32_t o = at(r); o >= 0) obj[o].away = true;
  }
  // The bits of SIZE bytes at OFF: those that they touch, or (ALL) those of which they are the whole.
  static uint64_t bits(const Obj &o, int64_t off, int64_t size, bool all) {
    int64_t end = std::min(off + size, o.size);
    off = std::max<int64_t>(off, 0);
    if (off >= end) return 0;
    const int64_t unit = 1ll << o.shift;
    int64_t a = (all ? off + unit - 1 : off) >> o.shift, b = (all && end != o.size ? end : end + unit - 1) >> o.shift;
    if (a >= b) return 0;
    return (b - a >= 64 ? ~0ull : (1ull << (b - a)) - 1) << a;
  }

  bool find() {
    root.assign(f.tmp.size(), -1);
    off.assign(f.tmp.size(), 0);
    for (const Ins &i : f.blk[0].ins)
      if (i.op == Alloc && f.isnum(i.a) && f.num(i.a) > 0 && f.num(i.a) < 1 << 24) {
        Obj o{i.to, f.num(i.a)};
        while ((o.size - 1) >> o.shift >= 64) o.shift++;
        root[i.to] = (int32_t)obj.size();
        obj.push_back(o);
      }
    if (obj.empty()) return false;
    for (int32_t b : f.order)   // (a definition comes before its uses, but for those of phis)
      for (const Ins &i : f.blk[b].ins) {
        if (i.op == Nop || i.op == Alloc) continue;
        if ((i.op == Copy || (i.op == Add && f.isnum(i.b))) && i.cls == P && at(i.a) >= 0) {
          const int64_t by = i.op != Add ? 0 : P == W ? (int32_t)f.num(i.b) : f.num(i.b);
          if (by > -(1ll << 31) && by < 1ll << 31 && std::abs(off[i.a]) < 1ll << 40) {
            root[i.to] = root[i.a];
            off[i.to] = off[i.a] + by;
            continue;
          }
        }
        if (i.op == Load || i.op == Blit) within(i.a, i.op == Load ? i.size : i.aux);
        if (i.op == Store || i.op == Blit) within(i.b, i.op == Store ? i.size : i.aux);
        if (i.op != Load && i.op != Blit) drop(i.a);   // (a store of the address, too)
        if (i.op != Store && i.op != Blit) drop(i.b);
        if (i.op == Select || i.op == Maskload || i.op == Maskstore) drop(i.aux);
        if (i.op == Call) {
          const CallInfo &c = f.calls[i.aux];
          drop(c.env);
          for (const Arg &a : c.args)
            if (a.type < 0) drop(a.r);
        }
      }
    for (int32_t b : f.order) {
      const Blk &k = f.blk[b];
      for (const Phi &p : k.phi)
        for (Ref r : p.arg) drop(r);
      if (k.jt != Jret || f.rettype < 0) drop(k.jarg);
    }
    int32_t n = 0;
    const size_t most = (4u << 20) / f.order.size();   // (objects behind these stay as they are)
    for (Obj &o : obj)
      if (!o.away && (size_t)n < most) obj[n++] = o;
    obj.resize(n);
    root.assign(f.tmp.size(), -1);
    for (int32_t k = 0; k < n; k++) root[obj[k].alloc] = k;
    for (int32_t b : f.order)
      for (const Ins &i : f.blk[b].ins)
        if ((i.op == Copy || i.op == Add) && i.cls == P && at(i.a) >= 0) root[i.to] = root[i.a];
    return n > 0;
  }

  // From the end of block B, whose LIVE is given, to its start. EDIT: the stores that nothing reads go, and the times of use are noted.
  void walk(int32_t bi, std::vector<uint64_t> &live, bool edit, int32_t num) {
    Blk &b = f.blk[bi];
    auto use = [&](int32_t o, int32_t n) {
      obj[o].lo = std::min(obj[o].lo, n);
      obj[o].hi = std::max(obj[o].hi, n);
    };
    auto read = [&](Ref r, int64_t size, int32_t n) {
      const int32_t o = at(r);
      if (o < 0) return;
      live[o] |= size < 0 ? bits(obj[o], 0, obj[o].size, false) : bits(obj[o], off[r], size, false);
      if (edit) use(o, n);
    };
    auto write = [&](Ins &i, int64_t size, int32_t n) {
      const int32_t o = at(i.b);
      if (o < 0) return true;
      if (!(live[o] & bits(obj[o], off[i.b], size, false))) {
        if (edit) i.op = Nop;
        return false;
      }
      live[o] &= ~bits(obj[o], off[i.b], size, true);
      if (edit) use(o, n);
      return true;
    };
    if (edit)
      for (size_t o = 0; o < obj.size(); o++)
        if (live[o]) use((int32_t)o, num + (int32_t)b.ins.size());
    if (b.jt == Jret && f.rettype >= 0) read(b.jarg, -1, num + (int32_t)b.ins.size());
    for (size_t k = b.ins.size(); k-- > 0;) {
      Ins &i = b.ins[k];
      const int32_t n = num + (int32_t)k;
      if (i.op == Load) read(i.a, i.size, n);
      else if (i.op == Store) write(i, i.size, n);
      else if (i.op == Blit) {
        if (write(i, i.aux, n)) read(i.a, i.aux, n);
      } else if (i.op == Call) {
        for (const Arg &a : f.calls[i.aux].args)
          if (a.type >= 0) read(a.r, -1, n);
      }
    }
    if (edit)
      for (size_t o = 0; o < obj.size(); o++)
        if (live[o]) use((int32_t)o, num);
  }

  void flow() {
    const size_t n = obj.size();
    in.assign(f.blk.size() * n, 0);
    std::vector<uint64_t> live(n);
    auto end = [&](int32_t b) {
      std::fill(live.begin(), live.end(), 0);
      f.blk[b].succs([&](int32_t s) {
        for (size_t o = 0; o < n; o++) live[o] |= in[s * n + o];
      });
    };
    for (bool again = true; again;) {
      again = false;
      for (size_t k = f.order.size(); k-- > 0;) {
        const int32_t b = f.order[k];
        end(b);
        walk(b, live, false, 0);
        if (!std::equal(live.begin(), live.end(), in.begin() + b * n)) {
          std::copy(live.begin(), live.end(), in.begin() + b * n);
          again = true;
        }
      }
    }
    int32_t num = 0;
    for (int32_t b : f.order) {
      end(b);
      walk(b, live, true, num);
      num += (int32_t)f.blk[b].ins.size() + 1;
    }
  }

  // Objects whose times do not meet take one place, the largest first.
  void share() {
    std::vector<int32_t> by;
    for (size_t o = 0; o < obj.size(); o++)
      if (obj[o].hi >= 0) by.push_back((int32_t)o);
    std::stable_sort(by.begin(), by.end(), [&](int32_t a, int32_t b) { return obj[a].size > obj[b].size; });
    std::vector<std::vector<int32_t>> place;
    bool any = false;
    for (int32_t o : by) {
      size_t k = place.size() > 64 ? place.size() - 64 : 0;
      for (; k < place.size(); k++)
        if (std::none_of(place[k].begin(), place[k].end(), [&](int32_t p) { return obj[p].lo <= obj[o].hi && obj[o].lo <= obj[p].hi; })) break;
      if (k == place.size()) place.emplace_back();
      else any = true;
      place[k].push_back(o);
    }
    if (!any) return;
    for (const auto &p : place) {
      const int32_t first = *std::min_element(p.begin(), p.end());   // (whose alloc comes first)
      for (int32_t o : p) obj[o].into = first;
    }
    std::vector<int64_t> size(obj.size(), 0);
    std::vector<uint8_t> align(obj.size(), 0);
    auto mine = [&](Ref r) { return r > 0 && root[r] >= 0 && obj[root[r]].alloc == r && obj[root[r]].into >= 0; };
    for (const Ins &i : f.blk[0].ins)
      if (i.op == Alloc && mine(i.to)) {
        const Obj &o = obj[root[i.to]];
        size[o.into] = std::max(size[o.into], o.size);
        align[o.into] = std::max(align[o.into], i.size);
      }
    for (Ins &i : f.blk[0].ins)
      if (i.op == Alloc && mine(i.to)) {
        const int32_t o = root[i.to];
        if (obj[o].into != o) {
          i.op = Nop;
          continue;
        }
        i.a = f.number(size[o]);
        i.size = align[o];
      }
    auto to = [&](Ref &r) {
      if (mine(r)) r = obj[obj[root[r]].into].alloc;
    };
    for (int32_t b : f.order) {
      for (Ins &i : f.blk[b].ins) {
        if (i.op == Nop || i.op == Alloc) continue;
        to(i.a);
        to(i.b);
        if (i.op == Call)
          for (Arg &a : f.calls[i.aux].args) to(a.r);
      }
      to(f.blk[b].jarg);
    }
  }
};

}  // namespace

// A call of R returns again, from a jump to the place behind it.
bool returnstwice(const Module &m, const Fn &f, Ref r) {
  if (r >= 0 || f.con[~r].sym < 0) return false;
  std::string_view s = m.syms[f.con[~r].sym];
  if (s.size() > 1 && s[0] == '"') s = s.substr(1, s.size() - 2);
  for (const char *n : {"setjmp", "_setjmp", "sigsetjmp", "__sigsetjmp", "savectx", "vfork", "getcontext", "__pathb_bsetjmp"})
    if (s == n) return true;
  return false;
}

void frame(Module &m, Fn &f) {
  if (!f.blk[0].pred.empty()) return;
  for (int32_t b : f.order)
    for (const Ins &i : f.blk[b].ins)
      if (i.op == Call && returnstwice(m, f, i.a)) return;   // (a store before the jump back is read behind it)
  Frame p{f, m.opt.ptr(), {}, {}, {}, {}};
  if (!p.find()) return;
  p.flow();
  p.share();
}

}  // namespace cg
