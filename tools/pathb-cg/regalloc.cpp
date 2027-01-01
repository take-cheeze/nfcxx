// The register allocation. First what is in registers where (Belady's rule over the distances of the next uses, as Braun and Hack do it for the SSA
// form): a value that has to leave its register is stored once, where it is made, and is read again where it is needed. What is then live at any point
// fits the registers, so the second walk only picks them: with hints, and with parallel moves where an instruction or a block wants others.
#include <algorithm>
#include <climits>
#include <memory>

#include "alloc.h"
#include "ir.h"

namespace cg {

namespace {

constexpr int32_t Inf = INT32_MAX / 2;
constexpr int32_t LoopExit = 100000;

inline int kind(uint8_t cls) { return isfp(cls) ? 1 : 0; }

enum Ev : uint8_t { EvictBefore, Reload, EvictAfter, Die };
struct Event {
  int32_t at;
  uint8_t ev;
  int32_t v;
};

struct Live {
  int32_t v, dist;
};

struct BlkInfo {
  std::vector<Live> in;                 // what is live at its start and how far the next use is
  std::vector<int32_t> wentry, wexit;   // what is in registers
  std::vector<std::pair<int32_t, int8_t>> rentry, rexit;
  std::vector<Event> ev;
  int32_t base = 0;                     // the position of its start in the function
};

struct Loc {
  enum K : uint8_t { R, M, C } k = R;   // a register, a frame object, something made anew (Alloc::made)
  int32_t n = 0;
  bool operator==(const Loc &o) const { return k == o.k && n == o.n; }
};
struct Move {
  Loc d, s;
  uint8_t cls;
};

struct Loop {
  int press[2] = {0, 0};
  bool call = false;
};
struct Cand {
  int32_t v, key;
};
struct Seg {
  int32_t a, b;
};

struct Scratch {
  std::vector<BlkInfo> bi;
  std::vector<char> spilled, cross;
  std::vector<int32_t> slot;            // the frame object of a value
  std::vector<int32_t> remat;           // f.made + 1 of the instruction that makes the value anew
  std::vector<MIns> made;
  std::vector<int8_t> reg, hint;
  std::vector<int32_t> hintv;
  std::vector<int32_t> nu;              // the position of the next use, in the block
  std::vector<int32_t> inr[2];
  std::vector<char> inW;
  std::vector<Loop> loops;
  std::vector<Cand> cand[2];            // (entry's)
  std::vector<int> seen;
  std::vector<int32_t> gone;
  std::vector<char> bytewise;           // mc.byte: the values whose low byte is read or written
  std::vector<int32_t> dying;
  std::vector<Move> cmv;                // (constrained's, kept for their memory)
  std::vector<int32_t> ckeep, cmove;
  std::vector<std::pair<int32_t, int8_t>> cfix;
  std::vector<int32_t> after, reload;
  std::vector<std::pair<int32_t, int8_t>> newreg;
  std::vector<int> mark;
  std::vector<char> dead_, hoisted;
  std::vector<char> isphi;

  // Per-pass scratch vectors
  std::vector<int32_t> defdepth, usedepth;
  std::vector<int32_t> live_D, live_touched;
  std::vector<Live> live_in;
  std::vector<int32_t> belady_next, belady_dout, belady_U, belady_stamp, belady_fixed, belady_again;
  std::vector<int32_t> slots_id, slots_vals, slots_last, slots_touched, slots_rep, slots_blocks;
  std::vector<std::vector<Seg>> slots_seg;
  std::vector<std::pair<int32_t, std::vector<Seg>>> slots_objs;
  std::vector<Seg> slots_join;
  std::vector<int32_t> hints_deep;
  std::vector<MIns> assign_o;
  std::vector<int32_t> assign_rest;
  std::vector<Move> assign_mv;
  std::vector<std::vector<int32_t>> edges_behind;
  std::vector<int32_t> edges_ss;
  std::vector<Move> edges_mv;
  std::vector<MIns> edges_o;
};

thread_local Scratch *spare_bundle = nullptr;

void release_spare_bundle() {
  delete spare_bundle;
  spare_bundle = nullptr;
}

struct BorrowBundle {
  std::unique_ptr<Scratch> buf;
  BorrowBundle() {
    if (spare_bundle) {
      buf.reset(spare_bundle);
      spare_bundle = nullptr;
    } else {
      buf = std::make_unique<Scratch>();
    }
  }
  ~BorrowBundle() {
    if (buf && !spare_bundle && Heap::on_exit(release_spare_bundle)) spare_bundle = buf.release();
  }
  BorrowBundle(const BorrowBundle &) = delete;
  BorrowBundle &operator=(const BorrowBundle &) = delete;
  Scratch &operator*() { return *buf; }
};

struct Alloc_ {
  MFn &f;
  const Machine &mc;
  int32_t nv;
  Scratch &sc;
  std::vector<BlkInfo> &bi;
  std::vector<char> &spilled, &cross;
  std::vector<int32_t> &slot;           // the frame object of a value
  std::vector<int32_t> &remat;          // f.made + 1 of the instruction that makes the value anew
  std::vector<MIns> &made;
  std::vector<int8_t> &reg, &hint;
  std::vector<int32_t> &hintv;
  std::vector<int32_t> &nu;
  std::vector<int32_t> (&inr)[2];
  std::vector<char> &inW;
  std::vector<Loop> &loops;
  std::vector<Cand> (&cand)[2];
  std::vector<int> &seen;
  std::vector<int32_t> &gone;
  std::vector<char> &bytewise;
  std::vector<int32_t> &dying;
  std::vector<Move> &cmv;
  std::vector<int32_t> &ckeep, &cmove;
  std::vector<std::pair<int32_t, int8_t>> &cfix;
  std::vector<int32_t> &after, &reload;
  std::vector<std::pair<int32_t, int8_t>> &newreg;
  std::vector<int> &mark;
  std::vector<char> &dead_, &hoisted;
  std::vector<char> &isphi;

  explicit Alloc_(MFn &fn, Scratch &sc_)
      : f(fn),
        mc(*fn.mc),
        nv((int32_t)fn.cls.size()),
        sc(sc_),
        bi(sc_.bi),
        spilled(sc_.spilled),
        cross(sc_.cross),
        slot(sc_.slot),
        remat(sc_.remat),
        made(sc_.made),
        reg(sc_.reg),
        hint(sc_.hint),
        hintv(sc_.hintv),
        nu(sc_.nu),
        inr(sc_.inr),
        inW(sc_.inW),
        loops(sc_.loops),
        cand(sc_.cand),
        seen(sc_.seen),
        gone(sc_.gone),
        bytewise(sc_.bytewise),
        dying(sc_.dying),
        cmv(sc_.cmv),
        ckeep(sc_.ckeep),
        cmove(sc_.cmove),
        cfix(sc_.cfix),
        after(sc_.after),
        reload(sc_.reload),
        newreg(sc_.newreg),
        mark(sc_.mark),
        dead_(sc_.dead_),
        hoisted(sc_.hoisted),
        isphi(sc_.isphi) {
    size_t nblk = fn.blk.size();
    if (bi.size() < nblk) bi.resize(nblk);
    for (size_t k = 0; k < nblk; k++) {
      bi[k].in.clear();
      bi[k].wentry.clear();
      bi[k].wexit.clear();
      bi[k].rentry.clear();
      bi[k].rexit.clear();
      bi[k].ev.clear();
      bi[k].base = 0;
    }
    spilled.assign(nv, 0);
    cross.assign(nv, 0);
    slot.assign(nv, -1);
    remat.assign(nv, 0);
    made.clear();
    reg.assign(nv, NoReg);
    hint.assign(nv, NoReg);
    hintv.assign(nv, 0);
    inr[0].clear();
    inr[1].clear();
    gone.clear();
    newreg.clear();
  }

  // fn(value, register it has to be in or NoReg, 1: a, 2: b, 0: another)
  template <class F> void uses(const MIns &i, F fn) const {
    if (i.a) fn(i.a, i.fa, 1);
    if (i.b) fn(i.b, i.fb, 2);
    if (i.c) fn(i.c, (int8_t)NoReg, 3);
    if (i.mem.base) fn(i.mem.base, (int8_t)NoReg, 0);
    if (i.mem.index) fn(i.mem.index, (int8_t)NoReg, 0);
    if (i.call >= 0)
      for (auto &u : f.calls[i.call].uses) fn(u.first, u.second, 0);
  }
  template <class F> void succs(const MBlk &b, F fn) const {
    if (b.s1 >= 0) fn(b.s1);
    if (b.s2 >= 0 && b.s2 != b.s1) fn(b.s2);
    for (int32_t t : b.tab) fn(t);
    if (b.eh >= 0) fn(b.eh);
  }
  static size_t predix(const MBlk &s, int32_t p) { return (size_t)(std::find(s.pred.begin(), s.pred.end(), p) - s.pred.begin()); }

  // ---- what is live, and the next uses

  void liveness() {
    size_t n = f.blk.size();
    std::vector<int32_t> &D = sc.live_D, &touched = sc.live_touched;
    std::vector<Live> &in = sc.live_in;
    D.assign(nv, Inf);
    touched.clear();
    in.clear();
    auto low = [&](int32_t v, int32_t d) {
      if (D[v] == Inf) touched.push_back(v);
      if (d < D[v]) D[v] = d;
    };
    // (without a jump back, the blocks after a block are done before it: once is exact)
    bool back = false;
    for (size_t k = 0; k < n; k++) succs(f.blk[k], [&](int32_t s) { back = back || (size_t)s <= k; });
    for (int round = 0, ch = 1; ch; round++) {
      ch = 0;
      for (size_t k = n; k-- > 0;) {
        MBlk &b = f.blk[k];
        touched.clear();
        int32_t len = (int32_t)b.ins.size() + 1;
        succs(b, [&](int32_t s) {
          int32_t far = f.blk[s].depth < b.depth || s == b.eh ? LoopExit : 0;
          for (const Live &l : bi[s].in) low(l.v, std::min(l.dist + len + far, Inf - 1));
          size_t pi = predix(f.blk[s], (int32_t)k);
          for (const MPhi &p : f.blk[s].phi)
            if (p.arg[pi].v) low(p.arg[pi].v, len + (far ? far / 2 : 0));
        });
        if (b.jreg) low(b.jreg, len - 1);
        for (size_t i = b.ins.size(); i-- > 0;) {
          const MIns &x = b.ins[i];
          if (x.d) D[x.d] = -1;
          if (x.d2) D[x.d2] = -1;
          uses(x, [&](int32_t v, int8_t, int) {
            if (D[v] == Inf) touched.push_back(v);
            D[v] = (int32_t)i;
          });
        }
        for (const MPhi &p : b.phi) D[p.d] = -1;
        if (k == 0)
          for (auto &p : f.params) D[p.first] = -1;
        in.clear();
        for (int32_t v : touched)
          if (D[v] >= 0 && D[v] < Inf) in.push_back({v, D[v]});
        for (int32_t v : touched) D[v] = Inf;
        for (const MIns &x : b.ins) {
          if (x.d) D[x.d] = Inf;
          if (x.d2) D[x.d2] = Inf;
        }
        for (const MPhi &p : b.phi) D[p.d] = Inf;
        if (k == 0)
          for (auto &p : f.params) D[p.first] = Inf;
        // (a value may be in the list twice when its use follows its definition's mark: the first keeps)
        std::sort(in.begin(), in.end(), [](const Live &a, const Live &c) { return a.v < c.v || (a.v == c.v && a.dist < c.dist); });
        in.erase(std::unique(in.begin(), in.end(), [](const Live &a, const Live &c) { return a.v == c.v; }), in.end());
        if (!back) {
        } else if (in.size() != bi[k].in.size()) ch = 1;
        else if (round < 2) ch = 1;   // (the distances are settled well enough after that)
        bi[k].in.assign(in.begin(), in.end());
      }
    }
    int32_t at = 0;
    for (size_t k = 0; k < n; k++) {
      bi[k].base = at;
      at += (int32_t)f.blk[k].ins.size() + 2;
    }
    end = at;
  }
  int32_t end = 0;

  // ---- what is in registers

  void spill(int32_t v) { spilled[v] = 1; }
  void drop(int32_t v) {
    auto &w = inr[kind(f.cls[v])];
    auto it = std::find(w.begin(), w.end(), v);
    *it = w.back();
    w.pop_back();
    inW[v] = 0;
  }
  void take(int32_t v) {
    inr[kind(f.cls[v])].push_back(v);
    inW[v] = 1;
  }

  // (a call keeps the registers of its kind that are saved: 8 bytes of them)
  bool kept(int32_t v) const { return f.cls[v] < X && (mc.saved & mc.regs[kind(f.cls[v])]); }
  void entry(int32_t k) {
    const MBlk &b = f.blk[k];
    for (int c = 0; c < 2; c++) {
      for (int32_t v : inr[c]) inW[v] = 0;
      inr[c].clear();
    }
    if (b.pad >= 0) {   // the unwinder brings nothing but the exception: all else is in memory, stored where it was made
      for (const MPhi &p : b.phi) spill(p.d);
      for (const Live &l : bi[k].in) spill(l.v);
      return;
    }
    bool header = b.loop == k;
    cand[0].clear();
    cand[1].clear();
    int npred = 0;
    if (!header) {   // what is in registers at the ends of the blocks before it
      for (int32_t p : b.pred)
        if (p < k) {
          npred++;
          for (int32_t v : bi[p].wexit) seen[v]++;
        }
    }
    // the values that are live in the loop and not read there: as many stay as it has registers for next to its own. (What is made anew
    // is in none: `pressure` does not count it either.)
    int room[2] = {0, 0};
    if (header) {
      const Loop &l = loops[k];
      for (int c = 0; c < 2; c++) room[c] = (l.call ? __builtin_popcountll(mc.saved & mc.regs[c]) : mc.count[c] - 2) - l.press[c];
      for (const Live &x : bi[k].in)
        if (x.dist >= LoopExit && !remat[x.v]) room[kind(f.cls[x.v])]++;
    }
    auto consider = [&](int32_t v, int32_t dist, int in) {
      int c = kind(f.cls[v]);
      int32_t key = dist;
      if (header) {
        if (dist >= LoopExit) {   // not read in the loop: only where the loop has room
          if (room[c] <= 0 || remat[v] || (loops[k].call && !kept(v))) return;
        } else if (c == 1 && !kept(v) && loops[k].call && dist > 24)
          return;
        else if (remat[v] && loops[k].call) {
          const MIns &m = made[remat[v] - 1];
          if (!m.fp && m.op == MLea && m.mem.slot >= 0) return;
        }
      } else {
        if (!in) return;
        if (in < npred) {
          // in a register behind some of them: worth a reload on the others when it is read soon and nothing colder pays for it
          if (dist > 32) return;
          for (int32_t p : b.pred)
            if (f.blk[p].depth < b.depth) return;
          key += 1000;
        }
      }
      cand[c].push_back({v, key});
    };
    for (const Live &l : bi[k].in) {
      if (f.home[l.v] >= 0 && header && l.dist >= LoopExit) continue;
      consider(l.v, l.dist, header ? 1 : seen[l.v]);
    }
    for (const MPhi &p : b.phi) {
      int in = 0;
      if (!header)
        for (int32_t q : b.pred) {
          const MPhiArg &a = p.arg[predix(b, q)];
          if (!a.v || std::find(bi[q].wexit.begin(), bi[q].wexit.end(), a.v) != bi[q].wexit.end()) in++;
        }
      int32_t d = nu[p.d];
      if (d >= Inf) d = Inf - 1;
      int c = kind(f.cls[p.d]);
      if (header ? d < LoopExit || loops[k].press[c] < mc.count[c] : in > 0 || d < 32) cand[c].push_back({p.d, d});
    }
    if (!header)
      for (int32_t p : b.pred)
        if (p < k)
          for (int32_t v : bi[p].wexit) seen[v] = 0;
    for (int c = 0; c < 2; c++) {
      std::sort(cand[c].begin(), cand[c].end(), [](const Cand &a, const Cand &d) { return a.key < d.key || (a.key == d.key && a.v < d.v); });
      for (const Cand &x : cand[c]) {
        if ((int)inr[c].size() >= mc.count[c]) break;
        if (header && x.key >= LoopExit && room[c]-- <= 0) break;   // (the nearest first)
        take(x.v);
      }
    }
    for (const MPhi &p : b.phi)
      if (!inW[p.d]) spill(p.d);
    for (const Live &l : bi[k].in)
      if (!inW[l.v]) spill(l.v);
  }

  void pressure() {
    loops.assign(f.blk.size(), {});
    for (size_t k = 0; k < f.blk.size(); k++) {
      const MBlk &b = f.blk[k];
      if (b.loop < 0) continue;
      Loop l;
      for (const Live &x : bi[k].in)
        if (!remat[x.v]) l.press[kind(f.cls[x.v])]++;
      for (const MIns &i : b.ins)
        if (i.op == MCall) l.call = true;
      // (the header of the loop around a loop is the loop of a block before its header)
      for (int32_t h = b.loop; h >= 0;) {
        Loop &o = loops[h];
        for (int c = 0; c < 2; c++) o.press[c] = std::max(o.press[c], l.press[c]);
        o.call = o.call || l.call;
        int32_t up = -1;
        for (int32_t p : f.blk[h].pred)
          if (p < h && f.blk[p].loop != h && f.blk[p].depth == f.blk[h].depth - 1) up = f.blk[p].loop;
        if (up == h) break;
        h = up;
      }
    }
  }

  RegSet fixedregs(const MFn &f, const MIns &i) const {
    RegSet F = i.clob;
    if (i.fa != NoReg) F |= bit(i.fa);
    if (i.fb != NoReg) F |= bit(i.fb);
    if (i.fd != NoReg) F |= bit(i.fd);
    if (i.fd2 != NoReg) F |= bit(i.fd2);
    if (i.call >= 0)
      for (auto &u : f.calls[i.call].uses) F |= bit(u.second);
    return F & ~bit(mc.itmp);
  }

  // Takes the one that is read last out of the registers, of those of class c that fn accepts.
  template <class F> int32_t farthest(int c, F ok) {
    int32_t best = 0, d = -1;
    for (int32_t v : inr[c])
      if (ok(v) && nu[v] > d) best = v, d = nu[v];
    return best;
  }

  void belady() {
    nu.assign(nv, Inf);
    inW.assign(nv, 0);
    seen.assign(nv, 0);
    pressure();
    std::vector<int32_t> &next = sc.belady_next, &dout = sc.belady_dout;
    std::vector<int32_t> &U = sc.belady_U, &stamp = sc.belady_stamp, &fixed = sc.belady_fixed;
    next.clear();
    dout.clear();
    U.clear();
    stamp.assign(nv, -1);
    fixed.assign(nv, -1);
    int32_t clock = 0;
    for (int32_t k = 0; k < (int32_t)f.blk.size(); k++) {
      MBlk &b = f.blk[k];
      BlkInfo &q = bi[k];
      int32_t n = (int32_t)b.ins.size();
      // the next uses, from its end: next has for each operand of each instruction (in their order) the use behind it
      dout.clear();
      auto low = [&](int32_t v, int32_t d) {
        if (nu[v] == Inf) dout.push_back(v);
        if (d < nu[v]) nu[v] = d;
      };
      for (const MPhi &p : b.phi) nu[p.d] = Inf;
      succs(b, [&](int32_t s) {
        int32_t far = f.blk[s].depth < b.depth || s == b.eh ? LoopExit : 0;
        for (const Live &l : bi[s].in) low(l.v, std::min(l.dist + n + 1 + far, Inf - 1));
        size_t pi = predix(f.blk[s], k);
        for (const MPhi &p : f.blk[s].phi)
          if (p.arg[pi].v) low(p.arg[pi].v, n + 1);
      });
      if (b.jreg) low(b.jreg, n);
      next.clear();
      for (int32_t i = n; i-- > 0;) {
        const MIns &x = b.ins[i];
        // (the definitions' next uses too, first)
        size_t at = next.size();
        uses(x, [&](int32_t v, int8_t, int) { next.push_back(nu[v]); });
        std::reverse(next.begin() + at, next.end());
        if (x.d2) next.push_back(nu[x.d2]);
        if (x.d) next.push_back(nu[x.d]);
        uses(x, [&](int32_t v, int8_t, int) { nu[v] = i; });
      }
      if (k == 0) {
        for (int c = 0; c < 2; c++) inr[c].clear();
        for (auto &p : f.params) {
          if (nu[p.first] < Inf) take(p.first);
        }
        for (int32_t v = 0; v < nv; v++)
          if (f.home[v] >= 0) spill(v), slot[v] = f.home[v];
      } else
        entry(k);
      q.wentry.reserve(inr[0].size() + inr[1].size());
      q.wentry = inr[0];
      q.wentry.insert(q.wentry.end(), inr[1].begin(), inr[1].end());

      auto event = [&](int32_t i, uint8_t e, int32_t v) {
        q.ev.push_back({i, e, v});
        if (e != Die) {
          if (e == Reload) take(v);
          else drop(v), spill(v);
        } else if (inW[v])
          drop(v);
      };
      for (int32_t i = 0; i < n; i++) {
        MIns &x = b.ins[i];
        int32_t dn = Inf, dn2 = Inf;
        if (x.d) dn = next.back(), next.pop_back();
        if (x.d2) dn2 = next.back(), next.pop_back();
        // an address or a number that is not read here, or only behind a call: made where it is
        if (x.d && remat[x.d] && !x.fp && (x.op == MImm || (x.op == MLea && !hoisted[x.d])) && !x.tied && !soon(b, i, dn)) {
          x.op = MGone;
          nu[x.d] = dn;
          continue;
        }
        U.clear();
        clock++;
        // stamp: read by it; fixed: only in registers of its own
        uses(x, [&](int32_t v, int8_t r, int) {
          int32_t nn = next.back();
          next.pop_back();
          nu[v] = nn;
          if (stamp[v] != clock) {
            stamp[v] = clock;
            fixed[v] = clock;
            U.push_back(v);
          }
          if (r == NoReg) fixed[v] = -1;
        });
        RegSet F = fixedregs(f, x);
        if (x.op == MCall && (mc.saved & mc.regs[1]))
          for (size_t j = inr[1].size(); j-- > 0;)
            if (int32_t v = inr[1][j]; f.cls[v] >= X && stamp[v] != clock) event(i, EvictBefore, v);
        // which operands stay in memory
        for (int32_t v : U) {
          if (inW[v] || fixed[v] == clock) continue;
          int only = 0;
          uses(x, [&](int32_t u, int8_t, int w) { if (u == v) only = only ? -1 : w ? w : -1; });
          bool can = !remat[v] && ((only == 1 && x.amem) || (only == 2 && x.bmem));
          if (can && only == 2 && x.mem.on) can = false;
          if (can && kind(f.cls[v]) == 1 && f.cls[v] == D && x.sz == 4 && x.op != MCvt) can = false;
          if (can && (nu[v] >= Inf || nu[v] > i + 12 || f.cls[v] >= X)) stamp[v] = -clock;   // (from its slot)
        }
        // room: what has to be outside of F
        bool dtied = x.tied && x.d && x.fd == NoReg;
        for (int c = 0; c < 2; c++) {
          int cap = mc.count[c] - (F & mc.regs[c] ? __builtin_popcountll(F & mc.regs[c]) : 0);
          int want = 0;
          for (int32_t v : U)
            if (kind(f.cls[v]) == c && stamp[v] == clock && fixed[v] != clock && !inW[v]) want++;   // reloads
          if (dtied && kind(f.cls[x.d]) == c && !(x.a && stamp[x.a] == clock && nu[x.a] >= Inf)) want++;
          if ((int)inr[c].size() + want <= cap) continue;   // (room for all of them, whatever they are)
          int have = 0;
          for (int32_t v : inr[c]) {
            if (stamp[v] == clock) {
              if (fixed[v] != clock) have++;
              else if (nu[v] < Inf && !stays(x, v)) have++;
            } else
              have++;
          }
          while (have + want > cap) {
            int32_t v = farthest(c, [&](int32_t u) { return stamp[u] != clock; });
            int32_t w = farthest(c, [&](int32_t u) { return stamp[u] == clock && fixed[u] == clock && nu[u] < Inf && !stays(x, u) && gone.end() == std::find(gone.begin(), gone.end(), u); });
            if (w && (!v || nu[w] > nu[v])) gone.push_back(w);
            else if (v) event(i, EvictBefore, v);
            else throw Error{"no registers left"};
            have--;
          }
        }
        for (int32_t v : U)
          if (!inW[v] && stamp[v] == clock && fixed[v] != clock) event(i, Reload, v);
        for (int32_t v : gone) event(i, EvictAfter, v);
        gone.clear();
        for (int32_t v : U)
          if (nu[v] >= Inf) event(i, Die, v);
        for (int c = 0; c < 2; c++) {
          int nd = (x.d && kind(f.cls[x.d]) == c) + (x.d2 && kind(f.cls[x.d2]) == c);
          while ((int)inr[c].size() + nd > mc.count[c]) event(i, EvictAfter, farthest(c, [&](int32_t) { return true; }));
        }
        if (x.op == MCall) {
          // mips / x86-64: an address in the frame (or on mips, a small number) is one instruction wherever it is made:
          // it takes no register over the call (which would be one that the function has to save), and is made again behind it
          std::vector<int32_t> &again = sc.belady_again;
          again.clear();
          for (auto &w : inr)
            for (int32_t v : w) {
              const MIns *m = remat[v] ? &made[remat[v] - 1] : nullptr;
              if (m && !m->fp && v != x.d && v != x.d2 &&
                  ((mc.arch == MP && m->op == MImm && m->imm >= -32768 && m->imm < 65536) ||
                   ((mc.arch == MP || mc.arch == X64) && m->op == MLea && m->mem.slot >= 0)))
                again.push_back(v);
              else cross[v] = 1;
            }
          for (int32_t v : again) event(i, EvictAfter, v);
        }
        if (x.d) {
          nu[x.d] = dn;
          if (dn < Inf) take(x.d);
        }
        if (x.d2) {
          nu[x.d2] = dn2;
          if (dn2 < Inf) take(x.d2);
        }
      }
      if (b.jreg) {
        if (!inW[b.jreg]) throw Error{"the index of a jump table"};
      }
      q.wexit.reserve(inr[0].size() + inr[1].size());
      q.wexit = inr[0];
      q.wexit.insert(q.wexit.end(), inr[1].begin(), inr[1].end());
      for (int32_t v : dout) nu[v] = Inf;
      for (const MIns &x : b.ins) {
        if (x.d) nu[x.d] = Inf;
        if (x.d2) nu[x.d2] = Inf;
      }
      for (const MPhi &p : b.phi) nu[p.d] = Inf;
    }
    // what an edge needs from memory
    for (int32_t k = 0; k < (int32_t)f.blk.size(); k++)
      succs(f.blk[k], [&](int32_t s) {
        for (int32_t v : bi[k].wexit) inW[v] = 2;
        for (int32_t v : bi[s].wentry)
          if (inW[v] != 2) {
            bool phi = false;
            for (const MPhi &p : f.blk[s].phi) phi = phi || p.d == v;
            if (!phi) spill(v);
          }
        size_t pi = predix(f.blk[s], k);
        for (const MPhi &p : f.blk[s].phi)
          if (p.arg[pi].v && inW[p.arg[pi].v] != 2) spill(p.arg[pi].v);
        for (int32_t v : bi[k].wexit) inW[v] = 0;
      });
  }
  static bool soon(const MBlk &b, int32_t i, int32_t next) {
    if (next >= (int32_t)b.ins.size()) return false;
    for (int32_t k = i + 1; k < next; k++)
      if (b.ins[k].op == MCall) return false;
    return true;
  }
  // the value stays where the instruction reads it: in a register of the instruction's that it does not change
  bool stays(const MIns &x, int32_t v) const {
    bool r = false;
    uses(x, [&](int32_t u, int8_t p, int) {
      if (u == v && p != NoReg && p != mc.itmp && !(x.clob & bit(p)) && p != x.fd) r = true;
    });
    return r;
  }

  // ---- the slots

  static bool meet(const std::vector<Seg> &x, const std::vector<Seg> &y) {
    size_t i = 0, j = 0;
    while (i < x.size() && j < y.size()) {
      if (x[i].b <= y[j].a) i++;
      else if (y[j].b <= x[i].a) j++;
      else return true;
    }
    return false;
  }
  void join(std::vector<Seg> &x, const std::vector<Seg> &y) {
    std::vector<Seg> &r = sc.slots_join;
    r.resize(x.size() + y.size());
    std::merge(x.begin(), x.end(), y.begin(), y.end(), r.begin(), [](const Seg &p, const Seg &q) { return p.a < q.a; });
    size_t n = 0;
    for (const Seg &s : r)
      if (n && r[n - 1].b >= s.a) r[n - 1].b = std::max(r[n - 1].b, s.b);
      else r[n++] = s;
    x.assign(r.begin(), r.begin() + n);
  }

  void slots() {
    std::vector<int32_t> &id = sc.slots_id, &vals = sc.slots_vals;
    id.assign(nv, -1);
    vals.clear();
    for (int32_t v = 1; v < nv; v++)
      if (spilled[v] && !remat[v] && slot[v] < 0) {
        id[v] = (int32_t)vals.size();
        vals.push_back(v);
      }
    if (vals.empty()) return;
    std::vector<std::vector<Seg>> &seg = sc.slots_seg;
    if (seg.size() < vals.size()) seg.resize(vals.size());
    for (size_t i = 0; i < vals.size(); i++) seg[i].clear();
    std::vector<int32_t> &last = sc.slots_last, &touched = sc.slots_touched;
    last.assign(nv, -1);
    touched.clear();
    for (size_t k = 0; k < f.blk.size(); k++) {
      const MBlk &b = f.blk[k];
      int32_t base = bi[k].base, e = base + (int32_t)b.ins.size() + 2;
      auto use = [&](int32_t v, int32_t p) {
        if (id[v] < 0) return;
        if (last[v] < 0) touched.push_back(v);
        if (p > last[v]) last[v] = p;
      };
      succs(b, [&](int32_t s) {
        for (const Live &l : bi[s].in) use(l.v, e);
        size_t pi = predix(f.blk[s], (int32_t)k);
        for (const MPhi &p : f.blk[s].phi)
          if (p.arg[pi].v) use(p.arg[pi].v, e);
      });
      for (size_t i = b.ins.size(); i-- > 0;) uses(b.ins[i], [&](int32_t v, int8_t, int) { use(v, base + 1 + (int32_t)i); });
      auto def = [&](int32_t v, int32_t p) {
        if (id[v] < 0) return;
        seg[id[v]].push_back({p, std::max(last[v], p + 1)});
      };
      for (const Live &l : bi[k].in) def(l.v, base);
      for (const MPhi &p : b.phi) def(p.d, base);
      if (k == 0)
        for (auto &p : f.params) def(p.first, base);
      for (size_t i = 0; i < b.ins.size(); i++) {
        if (b.ins[i].d) def(b.ins[i].d, base + 1 + (int32_t)i);
        if (b.ins[i].d2) def(b.ins[i].d2, base + 1 + (int32_t)i);
      }
      for (int32_t v : touched) last[v] = -1;
      touched.clear();
    }
    // the arguments of a phi in its own slot, where they do not meet
    std::vector<int32_t> &rep = sc.slots_rep;
    rep.resize(vals.size());
    for (size_t i = 0; i < rep.size(); i++) rep[i] = (int32_t)i;
    auto find = [&](int32_t i) {
      while (rep[i] != i) i = rep[i] = rep[rep[i]];
      return i;
    };
    std::vector<int32_t> &blocks = sc.slots_blocks;
    blocks.resize(f.blk.size());
    for (size_t i = 0; i < blocks.size(); i++) blocks[i] = (int32_t)i;
    std::stable_sort(blocks.begin(), blocks.end(), [&](int32_t a, int32_t b) { return f.blk[a].depth > f.blk[b].depth; });
    for (int32_t k : blocks)
      for (const MPhi &p : f.blk[k].phi) {
        if (id[p.d] < 0) continue;
        for (const MPhiArg &a : p.arg) {
          if (!a.v || id[a.v] < 0) continue;
          int32_t x = find(id[p.d]), y = find(id[a.v]);
          // (with a function that returns twice, a value may be read again after its last use in the order of the code)
          if (x == y || f.twice || meet(seg[x], seg[y])) continue;
          join(seg[x], seg[y]);
          rep[y] = x;
        }
      }
    std::vector<std::pair<int32_t, std::vector<Seg>>> &objs = sc.slots_objs;
    size_t nobjs = 0;
    for (size_t i = 0; i < vals.size(); i++) {
      if (find((int32_t)i) != (int32_t)i) continue;
      uint32_t size = f.cls[vals[i]] >= X ? bytes(f.cls[vals[i]]) : f.cls[vals[i]] == D ? 8 : mc.word;   // (a phi and its arguments are of one class)
      size_t o = 0;
      size_t from = nobjs > 64 ? nobjs - 64 : 0;
      for (o = from; o < nobjs; o++)
        if (!f.twice && f.objs[objs[o].first].size == size && !meet(objs[o].second, seg[i])) break;
      if (o == nobjs) {
        f.objs.push_back({size, std::min(size, 16u)});   // (as the frame is: 32 bytes are read and written unaligned)
        if (nobjs == objs.size()) objs.push_back({(int32_t)f.objs.size() - 1, {}});
        else {
          objs[nobjs].first = (int32_t)f.objs.size() - 1;
          objs[nobjs].second.clear();
        }
        nobjs++;
      }
      join(objs[o].second, seg[i]);
      slot[vals[i]] = objs[o].first;
    }
    for (size_t i = 0; i < vals.size(); i++) slot[vals[i]] = slot[vals[find((int32_t)i)]];
  }

  // ---- the registers

  std::vector<MIns> *out = nullptr;
  RegSet busy = 0;
  int32_t at[64];

  void hints() {
    std::vector<int32_t> &deep = sc.hints_deep;
    deep.assign(hintv.size(), -1);
    for (size_t k = f.blk.size(); k-- > 0;)   // the phi of the deepest loop
      succs(f.blk[k], [&](int32_t s) {
        size_t pi = predix(f.blk[s], (int32_t)k);
        for (const MPhi &p : f.blk[s].phi)
          if (int32_t v = p.arg[pi].v; v && f.blk[k].depth > deep[v]) hintv[v] = p.d, deep[v] = f.blk[k].depth;
      });
    for (size_t k = f.blk.size(); k-- > 0;) {
      const MBlk &b = f.blk[k];
      for (size_t i = b.ins.size(); i-- > 0;) {
        const MIns &x = b.ins[i];
        uses(x, [&](int32_t v, int8_t r, int) {
          if (r != NoReg && r != mc.itmp) hint[v] = r;
        });
        if ((x.tied || x.op == MAdd || x.op == MMov) && x.a && x.d) {
          if (hint[x.d] != NoReg && hint[x.a] == NoReg) hint[x.a] = hint[x.d];
          if (!hintv[x.a] && !(x.op == MAdd && x.b && hintv[x.d] == x.b)) hintv[x.a] = hintv[x.d];
        }
      }
    }
    for (const MBlk &b : f.blk)
      for (const MPhi &p : b.phi)
        if (hint[p.d] == NoReg)
          for (const MPhiArg &a : p.arg)
            if (a.v && hint[a.v] != NoReg) hint[p.d] = hint[a.v];
  }

  void bytewise_values() {
    bytewise.assign(nv, 0);
    if (!mc.byte) return;
    for (const MBlk &b : f.blk)
      for (const MIns &i : b.ins) {
        if (i.op == MSet) bytewise[i.d] = 1;
        if (i.a && i.size == 1 && (i.op == MStore || i.op == MAluMem || i.op == MExt)) bytewise[i.a] = 1;
      }
  }

  // (a register that is picked is written to, also when its value is gone behind the instruction)
  int pick(int32_t v, RegSet no) {
    int r = choose(v, no);
    f.used |= bit(r);
    return r;
  }
  int choose(int32_t v, RegSet no) {
    RegSet free = mc.regs[kind(f.cls[v])] & ~busy & ~no;
    if (!free) throw Error{"the register allocation lost count"};
    RegSet keep = free & mc.saved;
    bool c = cross[v];
    auto good = [&](int r) { return r != NoReg && (free >> r & 1) && (!c || (bit(r) & mc.saved)); };
    if (hintv[v] && good(reg[hintv[v]])) return reg[hintv[v]];
    if (good(hint[v])) return hint[v];
    if (hintv[v] && good(hint[hintv[v]])) return hint[hintv[v]];
    if (c && keep) free = keep & f.used ? keep & f.used : keep;
    else if (RegSet o = free & (~mc.saved | f.used)) free = o;
    if (!c && (free & ~mc.saved)) free &= ~mc.saved;
    if (mc.byte && (free & mc.byte) && bytewise[v]) free &= mc.byte;
    else if (mc.byte && (free & ~mc.byte)) free &= ~mc.byte;
    if (free & mc.near) return 63 - __builtin_clzll(free & mc.near);
    return __builtin_ctzll(free);
  }
  void set(int32_t v, int r) {
    reg[v] = (int8_t)r;
    busy |= bit(r);
    at[r] = v;
    f.used |= bit(r);
  }
  void unset(int32_t v) {
    if (reg[v] == NoReg) return;
    busy &= ~bit(reg[v]);
    reg[v] = NoReg;
  }

  static uint8_t bytes(uint8_t c) { return c == L || c == D ? 8 : c == X ? 16 : c == Y ? 32 : c == Z ? 64 : 4; }
  bool rv32() const { return mc.word == 4 && mc.arch == R64; }
  // the class of a word that goes through a float register: rv32's holds 4 bytes of it (fmv.w.x, flw, fsw), not 8
  uint8_t infreg(uint8_t c) const { return rv32() && bytes(c) == 4 ? (uint8_t)S : (uint8_t)D; }
  void mov(int d, int s, uint8_t cls) {
    MIns i;
    bool df = isfreg(d), sf = isfreg(s);
    i.op = df == sf ? MMov : MFmov;
    i.fp = df;
    i.afp = sf;
    i.sz = df != sf ? rv32() ? 4 : 8 : bytes(cls);
    i.d = d + 1;
    i.a = s + 1;
    out->push_back(i);
  }
  void load(int d, int32_t obj, uint8_t cls) {
    MIns i;
    i.op = MLoad;
    i.fp = isfreg(d);
    i.sz = i.size = bytes(cls);
    i.d = d + 1;
    i.mem.on = true;
    i.mem.slot = obj;
    out->push_back(i);
  }
  void store(int32_t obj, int s, uint8_t cls) {
    MIns i;
    i.op = MStore;
    i.fp = isfreg(s);
    i.sz = i.size = isfp(cls) ? bytes(cls) : 8;
    i.a = s + 1;
    i.mem.on = true;
    i.mem.slot = obj;
    out->push_back(i);
  }
  void remake(int d, int32_t m) {
    MIns i = made[m];
    i.d = d + 1;
    out->push_back(i);
  }
  Loc where(int32_t v) {
    if (reg[v] != NoReg) return {Loc::R, reg[v]};
    if (remat[v]) return {Loc::C, remat[v] - 1};
    if (slot[v] < 0) throw Error{"a value without a place"};
    return {Loc::M, slot[v]};
  }

  void parallel(std::vector<Move> &m) {
    m.erase(std::remove_if(m.begin(), m.end(), [](const Move &x) { return x.d == x.s; }), m.end());
    bool mem = false;
    for (const Move &x : m)
      if (x.d.k == Loc::M || x.s.k == Loc::M || x.d == Loc{Loc::R, mc.itmp}) mem = true;
    while (!m.empty()) {
      bool any = false;
      for (size_t i = 0; i < m.size();) {
        bool blocked = false;
        for (size_t j = 0; j < m.size() && !blocked; j++) blocked = j != i && m[j].s == m[i].d;
        // (what is made anew or comes from memory waits for the others: it holds no register)
        if (blocked) {
          i++;
          continue;
        }
        one(m[i]);
        m.erase(m.begin() + i);
        any = true;
      }
      if (any) continue;
      // a cycle: the first one's source aside
      if ((mc.word == 4 && mc.arch != R64) || (f.nofp && mem && !isfp(m[0].cls))) {   // (mc.itmp may be taken, XMM15 is not to be used)
        Loc d = m[0].d, s = m[0].s;
        MIns i;
        i.op = MXchg;
        i.sz = 8;
        i.d = code(d);
        i.a = code(s);
        out->push_back(i);
        m.erase(m.begin());
        for (Move &y : m) y.s = y.s == d ? s : y.s == s ? d : y.s;
        m.erase(std::remove_if(m.begin(), m.end(), [](const Move &z) { return z.d == z.s; }), m.end());
        continue;
      }
      Move &x = m[0];
      int t = !mem && !isfreg(x.s.n) ? (int)mc.itmp : (int)mc.ftmp;
      Loc s = x.s;
      if (s.k == Loc::R) mov(t, s.n, isfp(x.cls) ? x.cls : (uint8_t)L);
      else load(t, s.n, isfp(x.cls) ? x.cls : isfreg(t) ? infreg(x.cls) : (uint8_t)L);
      for (Move &y : m)
        if (y.s == s) y.s = {Loc::R, t};
      held = t;
    }
    held = NoReg;
  }
  static int32_t code(const Loc &l) { return l.k == Loc::R ? l.n + 1 : -(l.n + 1); }
  int held = NoReg;   // what holds the value that was put aside: what is left then is cycles of registers and slots
  void one(const Move &x) {
    if (x.d.k == Loc::R) {
      if (x.s.k == Loc::R) mov(x.d.n, x.s.n, x.cls);
      else if (x.s.k == Loc::M) load(x.d.n, x.s.n, x.cls);
      else remake(x.d.n, x.s.n);
      return;
    }
    if (x.s.k == Loc::R) {
      store(x.d.n, x.s.n, isfreg(x.s.n) && !isfp(x.cls) ? infreg(x.cls) : x.cls);
      return;
    }
    if (x.s.k == Loc::C && made[x.s.n].op == MImm && !made[x.s.n].fp && (mc.amode ? (int32_t)made[x.s.n].imm == made[x.s.n].imm : !made[x.s.n].imm)) {
      MIns i;
      i.op = MStore;
      i.sz = i.size = 8;
      i.hasimm = true;
      i.imm = made[x.s.n].imm;
      i.mem.on = true;
      i.mem.slot = x.d.n;
      out->push_back(i);
      return;
    }
    if (mc.word == 4 && mc.arch != R64) {   // (without a register: the emitter's push and pop)
      MIns i;
      if (x.s.k == Loc::C) i = made[x.s.n];
      else i.op = MMov, i.a = -(x.s.n + 1);
      i.sz = 4;
      i.d = -(x.d.n + 1);
      out->push_back(i);
      return;
    }
    int t = isfp(x.cls) ? (int)mc.ftmp : (int)mc.itmp;
    if (x.s.k == Loc::C) remake(t, x.s.n);
    else if (t == held) {   // (through the other one, 8 bytes at a time, whatever they are)
      t = t == mc.itmp ? (int)mc.ftmp : (int)mc.itmp;
      const uint8_t c = t == mc.itmp ? rv32() ? W : L : rv32() ? infreg(x.cls) : (uint8_t)D;
      for (int at = 0; at < bytes(x.cls); at += bytes(c)) {
        load(t, x.s.n, c);
        out->back().mem.disp = at;
        store(x.d.n, t, c);
        out->back().mem.disp = at;
      }
      return;
    } else load(t, x.s.n, isfp(x.cls) ? x.cls : (uint8_t)L);
    store(x.d.n, t, x.cls);
  }

  void saved(int32_t v) {   // the value was made in its register
    if (spilled[v] && !remat[v] && slot[v] != f.home[v]) store(slot[v], reg[v], f.cls[v]);
  }

  void ordinary(MIns &x) {
    // the operands
    int32_t a = x.a, b = x.b, d = x.d;
    auto place = [&](int32_t &r) {
      if (!r) return;
      Loc l = where(r);
      if (l.k == Loc::C) throw Error{"an operand that was not made"};
      r = l.k == Loc::R ? l.n + 1 : -(l.n + 1);
    };
    place(x.a);
    place(x.b);
    place(x.c);
    place(x.mem.base);
    place(x.mem.index);
    bool tied = x.tied && d;
    int dr = NoReg;
    if (tied) {
      RegSet no = 0;
      if (x.b > 0) no |= bit(x.b - 1);
      if (x.mem.base > 0) no |= bit(x.mem.base - 1);
      if (x.mem.index > 0) no |= bit(x.mem.index - 1);
      if (x.a > 0 && dead(a) && !(x.comm && hintv[d] == b && b && x.b > 0 && dead(b) && !x.hasimm && !x.mem.on)) dr = x.a - 1;
      else if (x.comm && x.b > 0 && dead(b) && !x.hasimm && !x.mem.on) {
        std::swap(x.a, x.b);
        dr = x.a - 1;
      } else {
        dr = pick(d, no);
        if (x.a > 0) mov(dr, x.a - 1, f.cls[d]);
        else load(dr, -x.a - 1, f.cls[d]);
        x.a = dr + 1;
      }
    }
    for (int32_t v : dying) unset(v);
    if (d) {
      if (!tied) {
        if (x.op == MAdd && x.b > 0 && !(busy & bit(x.b - 1)) && !(cross[d] && !(bit(x.b - 1) & mc.saved)) && (hintv[d] == b || (reg[hintv[d]] == NoReg && hint[d] == NoReg))) dr = x.b - 1;
        else if (x.op == MAdd && x.a > 0 && !(busy & bit(x.a - 1)) && !(cross[d] && !(bit(x.a - 1) & mc.saved)) && (hintv[d] == a || (reg[hintv[d]] == NoReg && hint[d] == NoReg))) dr = x.a - 1;
        else dr = pick(d, x.early && x.a > 0 ? bit(x.a - 1) : 0);
      }
      set(d, dr);
      x.d = dr + 1;
    }
    out->push_back(x);
    if (d) saved(d);
  }
  bool dead(int32_t v) const { return std::find(dying.begin(), dying.end(), v) != dying.end(); }

  void constrained(MIns &x, RegSet F) {
    std::vector<Move> &mv = cmv;
    // what stays or is read in any register: outside of F
    std::vector<int32_t> &keep = ckeep;
    std::vector<std::pair<int32_t, int8_t>> &fix = cfix;
    mv.clear(), keep.clear(), fix.clear();
    int32_t loose[4] = {0, 0, 0, 0};
    int nl = 0;
    uses(x, [&](int32_t v, int8_t r, int) {
      if (r != NoReg) fix.emplace_back(v, r);
      else loose[nl++] = v;
    });
    RegSet taken = 0;
    std::vector<int32_t> &move = cmove;
    move.clear();
    for (RegSet m = busy; m; m &= m - 1) {
      int r = __builtin_ctzll(m);
      int32_t v = at[r];
      bool ls = false;
      for (int i = 0; i < nl; i++) ls = ls || loose[i] == v;
      if (!ls) {
        if (dead(v) || std::find(after.begin(), after.end(), v) != after.end()) continue;   // (gone behind it)
        int8_t home = NoReg;
        if (stays(x, v))
          for (auto &u : fix)
            if (u.first == v && u.second != mc.itmp && !(x.clob & bit(u.second)) && u.second != x.fd) home = u.second;
        if (home != NoReg) {
          newreg.emplace_back(v, home);
          continue;
        }
      }
      if (F & bit(r)) move.push_back(v);
      else {
        taken |= bit(r);
        newreg.emplace_back(v, (int8_t)r);
      }
    }
    RegSet was = busy;
    for (int32_t v : reload) move.push_back(v);
    for (int32_t v : move) {
      busy = taken;
      int r = pick(v, F);
      taken |= bit(r);
      newreg.emplace_back(v, (int8_t)r);
      mv.push_back({{Loc::R, r}, where(v), f.cls[v]});
    }
    busy = was;
    for (auto &u : fix) mv.push_back({{Loc::R, u.second}, where(u.first), f.cls[u.first]});
    auto nr = [&](int32_t v) {
      for (auto &p : newreg)
        if (p.first == v) return (int)p.second;
      return (int)NoReg;
    };
    int dr = x.fd;
    if (x.tied && x.d && x.fd == NoReg) {
      if (int r = nr(x.a); r != NoReg && dead(x.a)) dr = r;
      else {
        busy = taken;
        dr = pick(x.d, F);
        busy = was;
        mv.push_back({{Loc::R, dr}, where(x.a), f.cls[x.d]});
      }
    }
    // the operands in their places
    auto place = [&](int32_t &o, int8_t fx) {
      if (!o) return;
      int r = fx != NoReg ? fx : nr(o);
      if (r == NoReg) {
        Loc l = where(o);
        if (l.k != Loc::M) throw Error{"an operand without a place"};
        o = -(l.n + 1);
      } else
        o = r + 1;
    };
    int32_t d = x.d, d2 = x.d2;
    if (x.tied && x.d && x.fd == NoReg) x.a = dr + 1;
    else place(x.a, x.fa);
    place(x.b, x.fb);
    place(x.mem.base, NoReg);
    place(x.mem.index, NoReg);
    parallel(mv);
    // behind it
    for (RegSet m = busy; m; m &= m - 1) reg[at[__builtin_ctzll(m)]] = NoReg;
    busy = 0;
    for (auto &p : newreg)
      if (!dead(p.first) && std::find(after.begin(), after.end(), p.first) == after.end()) set(p.first, p.second);
    newreg.clear();
    if (d) {
      if (dr == NoReg) dr = pick(d, 0);
      set(d, dr);
      x.d = dr + 1;
    }
    if (d2) {
      set(d2, x.fd2);
      x.d2 = x.fd2 + 1;
    }
    out->push_back(x);
    if (d) saved(d);
    if (d2) saved(d2);
  }

  // MFn::webs: a phi and its arguments are live across a call when one of them is, so that all of them ask for a register that a call keeps.
  void webs() {
    for (bool more = true; more;) {
      more = false;
      for (const MBlk &b : f.blk)
        for (const MPhi &p : b.phi) {
          bool c = cross[p.d];
          for (const MPhiArg &a : p.arg) c = c || (a.v && cross[a.v]);
          if (!c) continue;
          if (!cross[p.d]) cross[p.d] = 1, more = true;
          for (const MPhiArg &a : p.arg)
            if (a.v && !cross[a.v]) cross[a.v] = 1, more = true;
        }
    }
  }

  void assign() {
    if (f.webs) webs();
    hints();
    bytewise_values();
    std::vector<MIns> &o = sc.assign_o;
    std::vector<int32_t> &rest = sc.assign_rest;
    if (o.capacity() < 64) o.reserve(64);
    for (int32_t k = 0; k < (int32_t)f.blk.size(); k++) {
      MBlk &b = f.blk[k];
      BlkInfo &q = bi[k];
      o.clear();
      out = &o;
      for (RegSet m = busy; m; m &= m - 1) reg[at[__builtin_ctzll(m)]] = NoReg;
      busy = 0;
      if (k == 0) {
        std::vector<Move> &mv = sc.assign_mv;
        mv.clear();
        for (auto &p : f.params) {
          int32_t v = p.first;
          if (spilled[v] && !remat[v]) store(slot[v], p.second, f.cls[v]);
          if (std::find(q.wentry.begin(), q.wentry.end(), v) == q.wentry.end()) continue;
          int r = cross[v] ? pick(v, 0) : (busy & bit(p.second)) ? pick(v, 0) : (int)p.second;
          set(v, r);
          mv.push_back({{Loc::R, r}, {Loc::R, p.second}, f.cls[v]});
        }
        parallel(mv);
      } else {
        // as at the end of the block before it that runs most
        int32_t from = -1;
        for (int32_t p : b.pred)
          if (p < k && (from < 0 || f.blk[p].depth > f.blk[from].depth || (f.blk[p].depth == f.blk[from].depth && f.blk[from].cold))) from = p;
        rest.clear();
        for (auto &p : bi[from].rexit) mark[p.first] = p.second;
        for (int32_t v : q.wentry) {
          int r = mark[v];
          if (r != NoReg && !(cross[v] && !(bit(r) & mc.saved) && b.loop == k)) set(v, r);
          else rest.push_back(v);
        }
        size_t pi = predix(b, from);
        for (const MPhi &p : b.phi) {   // a phi in the register of its argument
          auto it = std::find(rest.begin(), rest.end(), p.d);
          if (it == rest.end()) continue;
          int32_t v = p.arg[pi].v;
          int r = v ? mark[v] : NoReg;
          if (r == NoReg || (busy & bit(r)) || (cross[p.d] && !(bit(r) & mc.saved))) continue;
          if (hintv[p.d] && reg[hintv[p.d]] != NoReg) continue;
          rest.erase(it);
          set(p.d, r);
        }
        for (auto &p : bi[from].rexit) mark[p.first] = NoReg;
        for (int32_t v : rest) set(v, pick(v, 0));
        for (const MPhi &p : b.phi)
          if (reg[p.d] != NoReg) saved(p.d);
      }
      q.rentry.reserve(q.wentry.size());
      for (int32_t v : q.wentry) q.rentry.emplace_back(v, reg[v]);
      size_t e = 0;
      for (int32_t i = 0; i < (int32_t)b.ins.size(); i++) {
        MIns x = b.ins[i];
        if (x.op == MGone) continue;
        RegSet F = fixedregs(f, x);
        bool fixed = F || x.op == MCall || x.op == MRet;
        dying.clear();
        after.clear();
        reload.clear();
        for (; e < q.ev.size() && q.ev[e].at == i; e++) {
          int32_t v = q.ev[e].v;
          switch (q.ev[e].ev) {
            case EvictBefore: unset(v); break;
            case Reload:
              if (fixed) {
                reload.push_back(v);
                break;
              }
              {
                Loc l = where(v);
                int r = pick(v, 0);
                set(v, r);
                if (l.k == Loc::C) remake(r, l.n);
                else load(r, l.n, f.cls[v]);
              }
              break;
            case EvictAfter: after.push_back(v); break;
            case Die: dying.push_back(v); break;
          }
        }
        int32_t d = x.d, d2 = x.d2;
        if (fixed) constrained(x, F);
        else {
          // (what leaves its register behind the instruction is as good as dead there)
          for (int32_t v : after) dying.push_back(v);
          ordinary(x);
        }
        // a result that nothing reads
        if (d && !lives(k, i, d)) unset(d);
        if (d2 && !lives(k, i, d2)) unset(d2);
      }
      q.rexit.reserve(q.wexit.size());
      for (int32_t v : q.wexit) q.rexit.emplace_back(v, reg[v]);
      if (b.jreg) b.jreg = reg[b.jreg] + 1;
      b.ins = o;
    }
    // (what the last block leaves in registers when it does not return: edges() takes a register of a phi for one that its block's entry says)
    for (RegSet m = busy; m; m &= m - 1) reg[at[__builtin_ctzll(m)]] = NoReg;
    busy = 0;
  }
  bool lives(int32_t, int32_t, int32_t v) const { return !dead_[v]; }

  // The moves between the blocks.
  void edges() {
    int32_t n = (int32_t)f.blk.size();
    std::vector<std::vector<int32_t>> &behind = sc.edges_behind;
    if (behind.size() < (size_t)n) behind.resize(n);
    for (int32_t k = 0; k < n; k++) behind[k].clear();
    std::vector<int32_t> &ss = sc.edges_ss;
    std::vector<Move> &mv = sc.edges_mv;
    std::vector<MIns> &o = sc.edges_o;
    for (int32_t k = 0; k < n; k++) {
      ss.clear();
      succs(f.blk[k], [&](int32_t s) {
        if (std::find(ss.begin(), ss.end(), s) == ss.end()) ss.push_back(s);
      });
      bool one = ss.size() == 1 && f.blk[k].eh < 0;
      if (one) {   // (all of a table's or a condition's targets are the same)
        f.blk[k].jt = Jjmp;
        f.blk[k].s1 = ss[0];
        f.blk[k].s2 = -1;
        f.blk[k].tab.clear();
      }
      for (int32_t s : ss) {
        mv.clear();
        for (auto &p : bi[k].rexit) mark[p.first] = p.second;
        auto from = [&](int32_t v) -> Loc {
          if (mark[v] != NoReg) return {Loc::R, mark[v]};
          if (remat[v]) return {Loc::C, remat[v] - 1};
          if (slot[v] < 0) throw Error{"a value without a place on an edge"};
          return {Loc::M, slot[v]};
        };
        const MBlk &t = f.blk[s];
        size_t pi = predix(t, k);
        for (const MPhi &p : t.phi) isphi[p.d] = 1;
        for (auto &p : bi[s].rentry) {
          if (!isphi[p.first]) mv.push_back({{Loc::R, p.second}, from(p.first), f.cls[p.first]});
          else reg[p.first] = p.second;
        }
        for (const MPhi &p : t.phi) {
          isphi[p.d] = 0;
          Loc d;
          if (reg[p.d] != NoReg) d = {Loc::R, reg[p.d]};
          else d = {Loc::M, slot[p.d]};
          reg[p.d] = NoReg;
          const MPhiArg &a = p.arg[pi];
          Loc src;
          if (a.v) {
            src = from(a.v);
            if (d.k == Loc::M && !remat[a.v] && spilled[a.v] && slot[a.v] == d.n) continue;   // it is there
          } else {
            made.push_back(constant(a, f.cls[p.d]));
            src = {Loc::C, (int32_t)made.size() - 1};
          }
          mv.push_back({d, src, f.cls[p.d]});
        }
        for (auto &p : bi[k].rexit) mark[p.first] = NoReg;
        o.clear();
        out = &o;
        parallel(mv);
        if (o.empty()) continue;
        if (one) {
          auto &v = f.blk[k].ins;
          v.insert(v.end(), o.begin(), o.end());
        } else if (t.pred.size() == 1) {
          auto &v = f.blk[s].ins;
          v.insert(v.begin(), o.begin(), o.end());
        } else {
          MBlk x;
          x.split = true;
          x.wide = f.blk[k].wide && t.wide;
          x.jt = Jjmp;
          x.s1 = s;
          x.pad = t.pad;   // (a landing pad of its own, with the same entry in the tables)
          x.depth = std::min(f.blk[k].depth, t.depth);
          x.cold = t.cold;
          x.loop = f.blk[k].loop == t.loop || t.depth > f.blk[k].depth ? f.blk[k].loop : t.loop;
          x.ins = o;
          int32_t id = (int32_t)f.blk.size();
          f.blk.push_back(std::move(x));
          MBlk &b = f.blk[k];
          if (b.s1 == s) b.s1 = id;
          if (b.s2 == s) b.s2 = id;
          if (b.eh == s) b.eh = id;
          for (int32_t &e : b.tab)
            if (e == s) e = id;
          behind[k].push_back(id);
        }
      }
    }
    f.layout.clear();
    for (int pass = 0; pass < 2; pass++)
      for (int32_t k = 0; k < n; k++) {
        if (f.blk[k].cold != (pass == 1) && !(k == 0 && pass == 0)) continue;
        if (k == 0 && pass == 1) continue;
        f.layout.push_back(k);
        for (int32_t s : behind[k]) f.layout.push_back(s);
      }
  }
  MIns constant(const MPhiArg &a, uint8_t k) {
    const Con &c = a.con;
    MIns i;
    i.sz = bytes(k);
    i.fp = isfp(k);
    if (c.sym >= 0) {
      if (i.fp) throw Error{"a symbol as a float"};
      i.sz = 8;
      i.op = c.thread ? MTls : MLea;
      i.mem.on = true;
      i.mem.sym = c.sym;
      i.mem.disp = c.v;
      i.mem.thread = c.ext;
      return i;
    }
    if (a.fcon >= 0) {
      i.op = MLoad;
      i.size = i.sz;
      i.mem.on = true;
      i.mem.fcon = a.fcon;
      return i;
    }
    i.op = MImm;
    i.imm = k == W ? (int64_t)(int32_t)c.v : k == S ? (int64_t)(uint32_t)c.v : c.v;
    return i;
  }

  void run() {
    if (!f.blk[0].pred.empty()) throw Error{"a jump to the entry block"};
    // what is as cheap to make again as to load
    dead_.assign(nv, 1);
    hoisted.assign(nv, 0);
    std::vector<int32_t> &defdepth = sc.defdepth, &usedepth = sc.usedepth;
    defdepth.assign(nv, -1);
    usedepth.assign(nv, -1);
    isphi.assign(nv, 0);
    mark.assign(nv, NoReg);
    for (const MBlk &b : f.blk) {
      if (b.jreg) {
        dead_[b.jreg] = 0;
        if (b.depth > usedepth[b.jreg]) usedepth[b.jreg] = b.depth;
      }
      for (const MPhi &p : b.phi)
        for (const MPhiArg &a : p.arg)
          if (a.v) {
            dead_[a.v] = 0;
            if (b.depth > usedepth[a.v]) usedepth[a.v] = b.depth;
          }
      for (const MIns &i : b.ins) {
        uses(i, [&](int32_t v, int8_t, int) {
          dead_[v] = 0;
          if (b.depth > usedepth[v]) usedepth[v] = b.depth;
        });
        if (!i.d || i.d2 || i.mem.base || i.mem.index) continue;
        if (i.op == MImm || (i.op == MLea && i.mem.on) || (i.op == MLoad && i.mem.fcon >= 0)) {
          made.push_back(i);
          remat[i.d] = (int32_t)made.size();
          if (i.op == MLea && i.mem.sym >= 0) defdepth[i.d] = b.depth;
        }
      }
    }
    for (int32_t v = 0; v < nv; v++)
      if (defdepth[v] >= 0 && usedepth[v] > defdepth[v]) hoisted[v] = 1;
    liveness();
    for (const MBlk &b : f.blk)
      if (b.zero) succs(b, [&](int32_t s) {
        for (const Live &l : bi[s].in)
          if (f.cls[l.v] == Y || f.cls[l.v] == Z) throw Error{"a vector of 32 bytes or more behind its loop"};
      });
    belady();
    slots();
    assign();
    edges();
  }
};

}  // namespace

void allocate(MFn &f) {
  BorrowBundle bundle;
  Alloc_ a(f, *bundle);
  a.run();
}

}  // namespace cg
