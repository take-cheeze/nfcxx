// On-stack replacement (pathb_jit_osr): a frame that is in a function's counting code goes over to new code at the start of a loop's round.
// The new code is the function's continuation at that block: the function's own IL with another entry, which loads every temporary that is
// live there from a buffer and jumps to the block. The counting code stores them to the buffer, calls the continuation and returns its
// result (profile in compile.cpp). Both sides take the blocks and the live temporaries from osr_plan, on the function as the parser leaves
// it, so they agree as long as they read the same text.
#include <algorithm>

#include "../pathb-cg/ir.h"
#include "jit.h"

namespace pjit {

using namespace cg;

// The blocks with a jump back (BACK), to a block that is on the way from the entry to them (HEAD): each loop has such a jump.
void loop_ends(const Fn &f, std::vector<char> &back, std::vector<char> &head) {
  const size_t n = f.blk.size();
  std::vector<char> state(n, 0);   // 1 on the way from the entry to here, 2 done
  back.assign(n, 0), head.assign(n, 0);
  std::vector<std::pair<int32_t, std::vector<int32_t>>> way;
  auto enter = [&](int32_t at) {
    state[(size_t)at] = 1;
    way.emplace_back(at, std::vector<int32_t>());
    f.blk[(size_t)at].succs([&](int32_t to) { way.back().second.push_back(to); });
  };
  enter(0);
  while (!way.empty()) {
    if (way.back().second.empty()) {
      state[(size_t)way.back().first] = 2;
      way.pop_back();
      continue;
    }
    const int32_t to = way.back().second.back();
    way.back().second.pop_back();
    if (state[(size_t)to] == 1) back[(size_t)way.back().first] = 1, head[(size_t)to] = 1;
    else if (!state[(size_t)to]) enter(to);
  }
}

namespace {

// Why no frame of the function can leave it, or null. The continuation is another frame: what reads the frame, or is the frame's own, cannot move.
// Landing pads can: the continuation has the function's pads for the calls that it makes, and the frame's call of the continuation has none, so
// an exception that leaves the continuation passes the frame, and each cleanup runs once, in the continuation.
const char *whole(const Module &m, const Fn &f) {
  if (f.variadic) return "it is variadic";
  if (f.rettype >= 0) return "it returns a structure";
  if (f.ret > D && f.ret != None) return "it returns a vector";
  if (f.ehc) return "its landing pad is every call's";
  for (const Param &p : f.params)
    if (p.env) return "it has an environment";
  for (size_t at = 0; at < f.blk.size(); at++) {
    const Blk &b = f.blk[at];
    if (b.s1 == 0 || b.s2 == 0 || std::find(b.tab.begin(), b.tab.end(), 0) != b.tab.end()) return "a jump goes to its entry";
    bool lead = at == 0;   // the allocs at the entry are places in the frame, which stays; another one moves the stack
    for (const Ins &i : b.ins) {
      lead = lead && i.op == Alloc;
      switch (i.op) {
        case Alloc:
          if (!lead || !f.isnum(i.a)) return "it takes room on the stack that is not a place in its frame";
          break;
        case Vastart: case Callhi: case Rethi: case Tlv: return "an operation of its frame";
        case Call:
          if (returnstwice(m, f, i.a)) return "it calls a function that returns twice";
          if (i.a < 0 && f.con[(size_t)~i.a].sym >= 0) {
            const std::string &s = m.syms[(size_t)f.con[(size_t)~i.a].sym];
            if (s == "__pathb_retaddr" || s == "__pathb_frameaddr" || s == "__pathb_sp") return "it asks for its frame";
          }
          break;
        default: break;
      }
    }
  }
  return nullptr;
}

template <class F> void uses(const Fn &f, const Ins &i, F fn) {
  fn(i.a), fn(i.b);
  if (i.op == Call) {
    fn(f.calls[(size_t)i.aux].env);
    for (const Arg &a : f.calls[(size_t)i.aux].args) fn(a.r);
  } else if (i.op == Select || i.op == Maskstore)
    fn(i.aux);
}

}  // namespace

const char *osr_plan(const Module &m, const Fn &f, OsrPlan &p) {
  p.heads.clear(), p.live.clear(), p.can.clear();
  if (const char *why = whole(m, f)) return why;
  const size_t n = f.blk.size(), nt = f.tmp.size(), w = (nt + 63) / 64;
  std::vector<char> back, head;
  loop_ends(f, back, head);
  for (size_t b = 0; b < n; b++)
    if (head[b]) p.heads.push_back((int32_t)b);
  if (p.heads.empty()) return "it has no loop";
  // Which temporaries are live behind the phis of each block: a temporary may have several definitions here, so it is a variable.
  // What a landing pad reads is live at the call that it follows, which ends its block: the call's result is not assigned on that way.
  std::vector<uint64_t> in(n * w, 0), out(n * w, 0), def(n * w, 0), phis(n * w, 0);
  std::vector<Ref> thrown(n, 0);   // the result of the call that a landing pad may follow, when nothing else in the block assigns it
  auto set = [&](std::vector<uint64_t> &v, size_t b, Ref t) { v[b * w + (size_t)t / 64] |= 1ull << (t % 64); };
  auto has = [&](const std::vector<uint64_t> &v, size_t b, Ref t) { return (v[b * w + (size_t)t / 64] >> (t % 64) & 1) != 0; };
  std::vector<char> mixed(nt, 0);   // defined with another class than its own: its bytes are not known
  for (const Param &q : f.params)
    if (q.cls != f.tmp[(size_t)q.r].cls) mixed[(size_t)q.r] = 1;
  for (size_t b = 0; b < n; b++) {
    const Blk &k = f.blk[b];
    for (const Phi &ph : k.phi) {
      set(phis, b, ph.to);
      if (ph.cls != f.tmp[(size_t)ph.to].cls) mixed[(size_t)ph.to] = 1;
    }
    for (const Ins &i : k.ins) {
      uses(f, i, [&](Ref r) {
        if (r > 0 && !has(def, b, r)) set(in, b, r);
      });
      if (i.to > 0 && i.op != Nop) {
        if (k.eh >= 0 && &i == &k.ins.back() && !has(def, b, i.to)) thrown[b] = i.to;
        set(def, b, i.to);
        if (i.cls != f.tmp[(size_t)i.to].cls) mixed[(size_t)i.to] = 1;
      }
    }
    if (k.jarg > 0 && !has(def, b, k.jarg)) set(in, b, k.jarg);
  }
  for (bool more = true; more;) {
    more = false;
    for (size_t b = n; b-- > 0;) {
      const Blk &k = f.blk[b];
      uint64_t *o = &out[b * w];
      k.succs([&](int32_t s) {
        const uint64_t *si = &in[(size_t)s * w], *sp = &phis[(size_t)s * w];
        for (size_t x = 0; x < w; x++) o[x] |= si[x] & ~sp[x];
        for (const Phi &ph : f.blk[(size_t)s].phi)
          for (size_t a = 0; a < ph.blk.size(); a++)
            if (ph.blk[a] == (int32_t)b && ph.arg[a] > 0) set(out, b, ph.arg[a]);
      });
      uint64_t *i = &in[b * w];
      const uint64_t *d = &def[b * w];
      for (size_t x = 0; x < w; x++) {
        const uint64_t v = i[x] | (o[x] & ~d[x]);
        if (v != i[x]) i[x] = v, more = true;
      }
      if (const Ref t = thrown[b]; t && !has(in, b, t) && has(in, (size_t)k.eh, t) && !has(phis, (size_t)k.eh, t)) set(in, b, t), more = true;
    }
  }
  for (int32_t h : p.heads) {
    std::vector<Ref> live;
    bool can = true;
    for (Ref t = 1; t < (Ref)nt; t++)
      if (has(in, (size_t)h, t)) {
        live.push_back(t);
        can = can && f.tmp[(size_t)t].cls <= D && !mixed[(size_t)t];
      }
    // (a landing pad reads the exception where it begins: it is not cut in two)
    p.can.push_back(can && live.size() <= OsrMost && f.blk[(size_t)h].pad < 0);
    p.live.push_back(std::move(live));
  }
  return nullptr;
}

std::string osr_name(const std::string &function, int32_t block) {
  const std::string tail = ".osr." + std::to_string(block);
  if (function.size() > 1 && function[0] == '"') return function.substr(0, function.size() - 1) + tail + "\"";
  return function + tail;
}

// F becomes its continuation at the K-th block of the plan: a function of the buffer's address, with F's result.
void osr_continuation(Fn &f, const OsrPlan &p, size_t k) {
  const int32_t h = p.heads[k];
  Blk e;
  const Ref buf = f.newtmp(L);
  f.tmp[(size_t)buf].blk = 0;   // (a parameter)
  std::vector<std::pair<Ref, Ref>> phi;   // the results of H's phis that are live, and what was loaded for them
  for (size_t n = 0; n < p.live[k].size(); n++) {
    const Ref t = p.live[k][n];
    Ref at = buf;
    if (n) {
      Ins a;
      a.op = Add, a.cls = L, a.to = at = f.newtmp(L), a.a = buf, a.b = f.number(8 * (int64_t)n);
      e.ins.push_back(a);
    }
    const uint8_t c = f.tmp[(size_t)t].cls;
    Ins l;
    l.op = Load, l.cls = c, l.size = c == W || c == S ? 4 : 8, l.a = at, l.to = t;
    for (const Phi &ph : f.blk[(size_t)h].phi)
      if (ph.to == t) l.to = f.newtmp(c), phi.emplace_back(t, l.to);
    // (one more definition of the temporary, for make_ssa)
    if (l.to == t && std::find(f.again.begin(), f.again.end(), t) == f.again.end()) f.again.push_back(t);
    e.ins.push_back(l);
  }
  e.jt = Jjmp, e.s1 = h;
  // The entry is another block now: it comes to H alone, where each phi takes the value that it had.
  for (size_t b = 0; b < f.blk.size(); b++)
    for (Phi &ph : f.blk[b].phi) {
      size_t to = 0;
      for (size_t a = 0; a < ph.blk.size(); a++)
        if (ph.blk[a] != 0) ph.blk[to] = ph.blk[a], ph.arg[to++] = ph.arg[a];
      ph.blk.resize(to), ph.arg.resize(to);
      if ((int32_t)b != h) continue;
      Ref v = f.number(0);   // (not live: any value)
      for (const auto &l : phi)
        if (l.first == ph.to) v = l.second;
      ph.blk.push_back(0), ph.arg.push_back(v);
    }
  f.blk[0] = std::move(e);
  f.params.clear();
  f.params.push_back({L, -1, buf, false});
  f.name = osr_name(f.name, h);
  f.exported = false;
}

}  // namespace pjit
