// What pathb_jit_tier does to a hot function before the code generator's passes: a call of a small function of its unit becomes that function's
// blocks, and a call of a temporary that the profile saw one callee of becomes a test and a call of that callee (which is inlined then).
// The functions are in the form that the parser leaves: blocks in no order, temporaries that may have several definitions (Fn::again), no
// predecessors yet. tools/pathb-cg has no inliner: Path B's passes inline before the IL is written, and know nothing of what ran.
#include <algorithm>

#include "../pathb-cg/ir.h"
#include "jit.h"

namespace pjit {

using namespace cg;

namespace {

bool plain(uint8_t cls, int32_t type, int8_t narrow, bool pair) { return cls <= D && type < 0 && !narrow && !pair; }

void several(Fn &f, Ref t) {
  if (t > 0 && std::find(f.again.begin(), f.again.end(), t) == f.again.end()) f.again.push_back(t);
}

}  // namespace

// A block's tail from instruction K on becomes a block of its own, with the block's jump. The phis that named the block name the new one.
int32_t cut(Fn &f, int32_t at, size_t k) {
  const int32_t rest = (int32_t)f.blk.size();
  f.blk.emplace_back();
  Blk &b = f.blk[(size_t)at], &r = f.blk[(size_t)rest];
  r.ins.assign(b.ins.begin() + (long)k, b.ins.end());
  b.ins.resize(k);
  r.jt = b.jt, r.jarg = b.jarg, r.loc = b.loc, r.s1 = b.s1, r.s2 = b.s2, r.tab = std::move(b.tab), r.eh = b.eh, r.cold = b.cold, r.rare = b.rare;
  b.jt = Jjmp, b.jarg = 0, b.s1 = rest, b.s2 = -1, b.tab.clear(), b.eh = -1;
  for (Blk &x : f.blk)
    for (Phi &p : x.phi)
      for (int32_t &from : p.blk)
        if (from == at) from = rest;
  return rest;
}

size_t inline_size(const Fn &f) {
  size_t n = f.blk.size();
  for (const Blk &b : f.blk) n += b.ins.size() + b.phi.size();
  return n;
}

// Whether the function can be a part of another: what is refused has a frame, a signature or tables of its own that the copy would not have.
bool inline_callee(const Module &m, const Fn &c) {
  if (c.variadic || c.rettype >= 0 || c.ehtab || !c.pads.empty()) return false;
  for (const Param &p : c.params)
    if (!plain(p.cls, p.type, p.narrow, p.pair) || p.env || c.tmp[(size_t)p.r].cls != p.cls) return false;
  for (size_t at = 0; at < c.blk.size(); at++) {
    const Blk &b = c.blk[at];
    if (b.pad >= 0 || b.eh >= 0) return false;
    bool lead = at == 0;   // the allocs at the entry are places in the frame; another one moves the stack
    for (const Ins &i : b.ins) {
      lead = lead && i.op == Alloc;
      switch (i.op) {
        case Alloc:
          if (!lead || !c.isnum(i.a)) return false;
          break;
        case Vastart: case Ehptr: case Ehsel: case Callhi: case Rethi: return false;
        case Call:
          if (returnstwice(m, c, i.a)) return false;
          if (i.a < 0 && c.con[(size_t)~i.a].sym >= 0) {   // (they read the frame of the function that calls them)
            const std::string &s = m.syms[(size_t)c.con[(size_t)~i.a].sym];
            if (s == "__pathb_retaddr" || s == "__pathb_frameaddr" || s == "__pathb_sp") return false;
          }
          break;
        default: break;
      }
    }
  }
  return true;
}

// The call K of block AT becomes the blocks of C, a copy. False, and nothing is changed: the call does not pass what C takes, one for one. FIRST and
// LAST (if not null) get the range of the copied blocks.
bool inline_call(Fn &f, int32_t at, size_t k, const Fn &c, int32_t *first, int32_t *last) {
  const Ins call = f.blk[(size_t)at].ins[k];
  {
    const CallInfo &ci = f.calls[(size_t)call.aux];
    // (a call that a landing pad follows, or that may not throw: the copy's calls would need the same)
    if (ci.variadic || ci.env || ci.rettype >= 0 || ci.eh == EhPad || ci.eh == EhTerm || ci.args.size() != c.params.size()) return false;
    for (size_t n = 0; n < ci.args.size(); n++)
      if (!plain(ci.args[n].cls, ci.args[n].type, ci.args[n].narrow, ci.args[n].pair) || ci.args[n].cls != c.params[n].cls) return false;
    if (call.to && (c.ret == None || c.ret != call.cls)) return false;
  }
  const std::vector<Arg> args = f.calls[(size_t)call.aux].args;
  std::vector<Ref> tmp(c.tmp.size(), 0);
  for (size_t t = 1; t < c.tmp.size(); t++) tmp[t] = f.newtmp(c.tmp[t].cls);
  auto ref = [&](Ref r) { return r > 0 ? tmp[(size_t)r] : r < 0 ? f.addcon(c.con[(size_t)~r]) : 0; };
  const int32_t rest = cut(f, at, k + 1), base = (int32_t)f.blk.size();
  f.blk[(size_t)at].ins.pop_back();   // the call
  f.blk[(size_t)at].s1 = base;
  // C's places in the frame are the function's
  size_t lead = 0, own = 0;
  while (lead < c.blk[0].ins.size() && c.blk[0].ins[lead].op == Alloc) lead++;
  while (own < f.blk[0].ins.size() && f.blk[0].ins[own].op == Alloc) own++;
  for (size_t n = 0; n < lead; n++) {
    Ins i = c.blk[0].ins[n];
    i.to = ref(i.to), i.a = ref(i.a), i.loc = 0;
    f.blk[0].ins.insert(f.blk[0].ins.begin() + (long)own++, i);
  }
  for (size_t n = 0; n < args.size(); n++) {
    Ins i;
    i.op = Copy, i.cls = args[n].cls, i.to = tmp[(size_t)c.params[n].r], i.a = args[n].r;
    f.blk[(size_t)at].ins.push_back(i);
  }
  f.blk.resize(f.blk.size() + c.blk.size());
  for (size_t n = 0; n < c.blk.size(); n++) {
    const Blk &from = c.blk[n];
    Blk &b = f.blk[(size_t)base + n];
    for (const Phi &p : from.phi) {
      Phi q;
      q.to = ref(p.to), q.cls = p.cls;
      for (int32_t x : p.blk) q.blk.push_back(x + base);
      for (Ref x : p.arg) q.arg.push_back(ref(x));
      b.phi.push_back(std::move(q));
    }
    for (size_t x = n ? 0 : lead; x < from.ins.size(); x++) {
      Ins i = from.ins[x];
      i.to = ref(i.to), i.a = ref(i.a), i.b = ref(i.b), i.loc = 0;
      if (i.op == Call) {
        CallInfo ci = c.calls[(size_t)i.aux];
        ci.env = ref(ci.env);
        for (Arg &a : ci.args) a.r = ref(a.r);
        i.aux = (int32_t)f.calls.size();
        f.calls.push_back(std::move(ci));
      } else if (i.op == Select || i.op == Maskstore)
        i.aux = ref(i.aux);
      b.ins.push_back(i);
    }
    b.jt = from.jt, b.cold = from.cold;
    if (from.jt == Jret) {   // the result, and on behind the call
      if (call.to) {
        Ins i;
        i.op = Copy, i.cls = call.cls, i.to = call.to, i.a = ref(from.jarg);
        b.ins.push_back(i);
      }
      b.jt = Jjmp, b.s1 = rest;
      continue;
    }
    b.jarg = ref(from.jarg);
    b.s1 = from.s1 < 0 ? -1 : from.s1 + base, b.s2 = from.s2 < 0 ? -1 : from.s2 + base;
    for (int32_t x : from.tab) b.tab.push_back(x + base);
  }
  several(f, call.to);
  for (Ref t : c.again) several(f, tmp[(size_t)t]);
  f.leaf = f.leaf && c.leaf;
  if (first) *first = base, *last = base + (int32_t)c.blk.size();
  return true;
}

// The call K of block AT, of a temporary, becomes
//     if (the temporary == TARGET) a call of TARGET; else the call as it was
// and the new call's block is the result. -1: the call is one that a landing pad follows.
int32_t guard_call(Fn &f, int32_t at, size_t k, Ref target) {
  const Ins call = f.blk[(size_t)at].ins[k];
  if (f.calls[(size_t)call.aux].eh == EhPad) return -1;
  const int32_t rest = cut(f, at, k + 1), direct = rest + 1, other = rest + 2;
  f.blk.resize(f.blk.size() + 2);
  Blk &b = f.blk[(size_t)at];
  b.ins.pop_back();
  Ins test;
  test.op = Cmp, test.cls = W, test.cc = CcE, test.acls = L, test.to = f.newtmp(W), test.a = call.a, test.b = target;
  b.ins.push_back(test);
  b.jt = Jnz, b.jarg = test.to, b.s1 = direct, b.s2 = other;
  Ins to = call;
  to.a = target, to.aux = (int32_t)f.calls.size();
  f.calls.push_back(f.calls[(size_t)call.aux]);
  f.blk[(size_t)direct].ins.push_back(to);
  f.blk[(size_t)other].ins.push_back(call);
  for (int32_t x : {direct, other}) f.blk[(size_t)x].jt = Jjmp, f.blk[(size_t)x].s1 = rest;
  several(f, call.to);
  return direct;
}

// Where each temporary is defined, which the parser keeps and the passes read.
void redefine(Fn &f) {
  for (size_t at = 0; at < f.blk.size(); at++) {
    for (const Phi &p : f.blk[at].phi) f.tmp[(size_t)p.to].blk = (int32_t)at, f.tmp[(size_t)p.to].ins = -1;
    const std::vector<Ins> &v = f.blk[at].ins;
    for (size_t n = 0; n < v.size(); n++)
      if (Ref t = v[n].to; t > 0 && v[n].op != Nop) f.tmp[(size_t)t].blk = (int32_t)at, f.tmp[(size_t)t].ins = (int32_t)n;
  }
}

}  // namespace pjit
