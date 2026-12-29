// C-SKY's CK803 computes on words alone: floats are the words of their bits, which libgcc's functions work on (or, with an FPU, an Fpw on
// those of single precision), and atomic operations and thread-local variables are calls too. This runs on the SSA form before split_longs,
// which turns what is left of class l into pairs of words.
//
// mips_psp: the Allegrex's FPU has single precision only. Those floats stay what they are, in its registers; doubles are words as above.
// The EABI passes an aggregate of more than a word by its address, and the callee copies it: both are done here.
#include <algorithm>

#include "ir.h"

namespace cg {

namespace {

struct Soften {
  Module &m;
  Fn &f;
  std::vector<uint8_t> was;    // the classes of the temporaries
  std::vector<Ins> out;
  std::vector<std::pair<Con, Ref>> tls;   // of this block
  int32_t loc = 0;
  const bool fs;               // floats of single precision stay: mips, and rv32 with an FPU
  const bool fd;               // and those of double precision: rv32 ilp32d
  Ref slot = 0;                // ilp32d: the 8 bytes through which a double's bits move to and from two words
  Soften(Module &mod, Fn &fn) : m(mod), f(fn), fs(mod.opt.mips || mod.opt.flen), fd(mod.opt.flen == 64) {}
  bool stays(uint8_t c) const { return (c == S && fs) || (c == D && fd); }

  uint8_t word(uint8_t c) const { return c == S ? fs ? S : W : c == D ? fd ? D : L : c; }
  // a constant of class s is kept as a word is, with its sign
  Ref bits(Ref r, uint8_t c) { return c == S && !fs && f.isnum(r) ? f.number((int32_t)f.num(r)) : r; }
  // mips: an aggregate that is passed by its address (what has gcc's DImode or DFmode is not)
  bool byref(int32_t type) const { return m.opt.mips && type >= 0 && m.types[type].size > 4 && !(m.types[type].size == 8 && m.types[type].align >= 8); }
  std::vector<std::pair<Ref, uint32_t>> known;   // mips: such parameters and their copies, with the alignment
  Ins &put(uint8_t op, uint8_t cls, Ref a, Ref b, Ref to) {
    Ins i;
    i.op = op;
    i.cls = i.acls = cls;
    i.a = a;
    i.b = b;
    i.to = to;
    i.loc = loc;
    out.push_back(i);
    return out.back();
  }
  Ref op(uint8_t o, uint8_t cls, Ref a, Ref b = 0) {
    Ref to = f.newtmp(cls);
    put(o, cls, a, b, to);
    return to;
  }
  void call(const char *name, uint8_t cls, Ref to, std::vector<Arg> args) {
    Con c;
    c.sym = m.sym(name);
    CallInfo ci;
    ci.eh = EhNever;
    ci.args = std::move(args);
    f.leaf = false;
    f.calls.push_back(std::move(ci));
    put(Call, cls, f.addcon(c), 0, to).aux = (int32_t)f.calls.size() - 1;
  }
  Ref thread(Ref r, uint8_t cls) {   // (an address that is used as a long)
    Ref t = thread(r);
    if (t == r || cls != L) return t;
    widen(t, r = f.newtmp(L));
    return r;
  }
  Ref thread(Ref r) {   // emulated thread-local storage: __emutls_v.NAME says where the value is
    if (r >= 0 || !f.con[~r].thread || !m.opt.emutls()) return r;
    Con c = f.con[~r];
    int64_t off = c.v;
    c.v = 0;
    Ref at = 0;
    for (auto &p : tls)
      if (p.first == c) at = p.second;
    if (!at) {
      std::string s = m.syms[c.sym];
      Con v;
      v.sym = m.sym(s[0] == '"' ? "\"__emutls_v." + s.substr(1) : "__emutls_v." + s);
      call("__emutls_get_address", W, at = f.newtmp(W), {{W, -1, f.addcon(v)}});
      tls.emplace_back(c, at);
    }
    return off ? op(Add, W, at, f.number(off)) : at;
  }

  // R's low two bits are known to be 0: a fixed allocation, and word offsets from it
  bool aligned(Ref r, int depth = 0) const {
    if (r <= 0 || depth > 8) return false;
    for (auto &k : known)
      if (k.first == r) return k.second >= 4;
    const Tmp &t = f.tmp[r];
    if (t.ins < 0) {
      for (const Param &p : f.params)
        if (p.r == r && p.type >= 0) return m.types[p.type].align >= 4;
      return false;
    }
    const Ins &d = orig(t);
    switch (d.op) {
      case Alloc: return true;
      case Copy: return aligned(d.a, depth + 1);
      case Add: return (f.isnum(d.b) && !(f.num(d.b) & 3) && aligned(d.a, depth + 1)) || (f.isnum(d.a) && !(f.num(d.a) & 3) && aligned(d.b, depth + 1));
      case Call: return f.calls[d.aux].rettype >= 0 && m.types[f.calls[d.aux].rettype].align >= 4;
    }
    return false;
  }
  std::vector<std::vector<Ins>> before;   // the instructions as they were (Tmp::ins)
  const Ins &orig(const Tmp &t) const { return before[t.blk][t.ins]; }

  void arith(const Ins &i) {
    bool s = i.cls == S;
    if (stays(i.cls)) return out.push_back(i);
    Ref a = bits(i.a, i.cls), b = bits(i.b, i.cls);
    if (s && m.opt.hardfp) {
      put(Fpw, W, a, b, i.to).cc = i.op == Add ? FpAdd : i.op == Sub ? FpSub : i.op == Mul ? FpMul : FpDiv;
      return;
    }
    std::string n = i.op == Add ? "__add" : i.op == Sub ? "__sub" : i.op == Mul ? "__mul" : "__div";
    uint8_t c = word(i.cls);
    call((n + (s ? "sf3" : "df3")).c_str(), c, i.to, {{c, -1, a}, {c, -1, b}});
  }
  void compare(const Ins &i) {
    bool s = i.acls == S;
    if (stays(i.acls)) return out.push_back(i);
    Ref a = bits(i.a, i.acls), b = bits(i.b, i.acls);
    if (s && m.opt.hardfp) {
      uint8_t cc = 0;
      switch (i.cc) {
        case CcFE: case CcE: cc = FpEq; break;
        case CcFNE: case CcNE: cc = FpNe; break;
        case CcB: cc = FpLt; break;
        case CcA: cc = FpLt, std::swap(a, b); break;
        case CcAE: cc = FpGe; break;
        case CcBE: cc = FpGe, std::swap(a, b); break;
        case CcP: cc = FpUn; break;
        case CcNP: cc = FpOr; break;
        default: throw Error{"a condition"};
      }
      Ref to = i.cls == L ? f.newtmp(W) : i.to;
      put(Fpw, W, a, b, to).cc = cc;
      if (to != i.to) widen(to, i.to);
      return;
    }
    const char *n;
    uint8_t cc;   // of its result and 0 (an unordered pair gives what makes that false)
    switch (i.cc) {
      case CcFE: case CcE: n = "__eq", cc = CcE; break;
      case CcFNE: case CcNE: n = "__ne", cc = CcNE; break;
      case CcB: n = "__lt", cc = CcL; break;
      case CcBE: n = "__le", cc = CcLE; break;
      case CcA: n = "__gt", cc = CcG; break;
      case CcAE: n = "__ge", cc = CcGE; break;
      case CcP: n = "__unord", cc = CcNE; break;
      case CcNP: n = "__unord", cc = CcE; break;
      default: throw Error{"a condition"};
    }
    uint8_t c = word(i.acls);
    Ref r = f.newtmp(W);
    call((std::string(n) + (s ? "sf2" : "df2")).c_str(), W, r, {{c, -1, a}, {c, -1, b}});
    Ins &t = put(Cmp, i.cls, r, f.number(0), i.to);
    t.cc = cc;
    t.acls = W;
  }
  // R, of class FROM, as a value of class TO of the same 8 bytes: rv32 has no instruction between a double and two words
  void store_load(Ref r, uint8_t from, uint8_t to, Ref res) {
    if (!slot) slot = f.newtmp(W);
    Ins &st = put(Store, from, r, slot, 0);
    st.size = 8;
    put(Load, to, slot, 0, res).size = 8;
  }
  // rv32 with an FPU: a float that no float register takes (all 8 are in use, or it is variadic) goes as the words of its bits
  Ref words(Ref r, uint8_t c) {
    if (f.isnum(r)) return c == S ? f.number((int32_t)f.num(r)) : r;
    Ref to = f.newtmp(c == S ? W : L);
    if (c == S) put(Cast, W, r, 0, to).acls = S;
    else store_load(r, D, L, to);
    return to;
  }
  struct Taken { int ni = 0, ns = 0; };
  // Whether the argument of class C and type TYPE is such a float; T counts the registers as r64-isel.cpp hands them out
  bool to_words(uint8_t c, int32_t type, bool var, Taken &t) const {
    if (type >= 0) {
      const Type &a = m.types[type];
      if (int n = var ? 0 : rv32_floats(a, m.opt.flen)) {
        int nf = 0;
        for (const Type::Leaf &l : a.leaves) nf += l.fp;
        if (t.ns + nf <= 8 && t.ni + n - nf <= 8) {
          t.ns += nf, t.ni += n - nf;
          return false;
        }
      }
      t.ni += a.dark || a.size > 8 ? 1 : (a.size + 3) / 4;
      return false;
    }
    if (stays(c) && !var && t.ns < 8) return t.ns++, false;
    t.ni += c == L || c == D ? 2 : 1;
    return stays(c);
  }
  void widen(Ref r, Ref to) {
    Ins &e = put(Ext, L, r, 0, to);
    e.size = 4;
    e.acls = W;
  }
  void convert(const Ins &i) {
    Ref a = bits(i.a, i.acls);
    bool s = i.cls == S || i.acls == S;
    // (the FPU converts between a float and a signed word)
    if (fs && ((i.op == Sitof && i.cls == S && i.acls == W) || (i.op == Ftosi && i.cls == W && i.acls == S))) return out.push_back(i);
    if (m.opt.flen && ((i.op == Uitof && stays(i.cls) && i.acls == W) || (i.op == Ftoui && i.cls == W && stays(i.acls)) ||
                       (fd && ((i.op == Sitof && i.acls == W) || (i.op == Ftosi && i.cls == W) || i.op == Exts || i.op == Truncd))))
      return out.push_back(i);
    if (m.opt.hardfp && s && (i.cls == W || i.acls == W) && i.op != Exts && i.op != Truncd) {
      put(Fpw, W, a, 0, i.to).cc = i.op == Ftosi ? FpToi : i.op == Ftoui ? FpTou : i.op == Sitof ? FpOfi : FpOfu;
      return;
    }
    std::string n;
    if (i.op == Exts) n = "__extendsfdf2";
    else if (i.op == Truncd) n = "__truncdfsf2";
    else if (i.op == Ftosi || i.op == Ftoui) n = std::string(i.op == Ftosi ? "__fix" : "__fixuns") + (s ? "sf" : "df") + (i.cls == W ? "si" : "di");
    else n = std::string(i.op == Sitof ? "__float" : "__floatun") + (i.acls == W ? "si" : "di") + (s ? "sf" : "df");
    call(n.c_str(), word(i.cls), i.to, {{word(i.acls), -1, a}});
  }

  Ins pair;   // the cmpxchg0 of the next cmpxchg1
  void one(Ins i) {
    loc = i.loc;
    if (i.op == Call) {
      Ref env = thread(f.calls[i.aux].env);   // (it may move the calls)
      f.calls[i.aux].env = env;
      Taken taken;
      if (const CallInfo &c = f.calls[i.aux]; m.opt.flen && c.rettype >= 0)
        if (const Type &t = m.types[c.rettype]; !rv32_floats(t, m.opt.flen) && (t.dark || t.size > 8)) taken.ni = 1;   // (its address)
      for (size_t k = 0; k < f.calls[i.aux].args.size(); k++) {
        Arg a = f.calls[i.aux].args[k];
        a.r = a.type >= 0 ? thread(a.r) : thread(bits(a.r, a.cls), a.cls);
        const CallInfo &ci = f.calls[i.aux];
        if (m.opt.flen && to_words(a.cls, a.type, ci.variadic && (int32_t)k >= ci.named, taken))
          a.r = words(a.r, a.cls), a.cls = a.cls == S ? W : L, a.pair = a.cls == L;
        a.cls = word(a.cls);
        if (byref(a.type)) a.type = -1, a.cls = W;
        f.calls[i.aux].args[k] = a;
      }
      i.a = thread(i.a);
      if (f.calls[i.aux].rettype < 0) i.cls = i.acls = word(i.cls);
      out.push_back(i);
      return;
    }
    i.a = i.op == Copy || i.op == Store ? thread(i.a, i.cls) : thread(i.a);
    i.b = thread(i.b);
    switch (i.op) {
      case Add: case Sub: case Mul: case Div:
        if (isfp(i.cls)) return arith(i);
        break;
      case Neg:
        if (!isfp(i.cls) || stays(i.cls)) break;
        put(Xor, word(i.cls), bits(i.a, i.cls), i.cls == S ? f.number(INT32_MIN) : f.number(INT64_MIN), i.to);
        return;
      case Cmp:
        if (isfp(i.acls)) return compare(i);
        break;
      case Exts: case Truncd: case Ftosi: case Ftoui: case Sitof: case Uitof: return convert(i);
      case Cast:
        if (fs && (i.cls == S || i.acls == S)) return out.push_back(i);
        if (fd && i.cls == D && i.acls == L) return store_load(i.a, L, D, i.to);
        if (fd && i.cls == L && i.acls == D) return store_load(i.a, D, L, i.to);
        put(Copy, word(i.cls), bits(i.a, i.acls), 0, i.to);
        return;
      case Xadd:
        call(i.cls == L ? "__atomic_fetch_add_8" : "__atomic_fetch_add_4", i.cls, i.to, {{W, -1, i.a}, {i.cls, -1, i.b}, {W, -1, f.number(5)}});
        return;
      case Cmpxchg0: pair = i; return;
      case Cmpxchg1:
        if (i.a != pair.to || !pair.to) throw Error{"a cmpxchg1 whose first operand is not the cmpxchg0 before it"};
        call(i.cls == L ? "__sync_val_compare_and_swap_8" : "__sync_val_compare_and_swap_4", i.cls, i.to, {{W, -1, pair.a}, {i.cls, -1, pair.b}, {i.cls, -1, i.b}});
        return;
      case Alloc:   // (sp is a multiple of 4 only: within a larger one)
        if (const int unit = m.opt.mips ? 8 : 4; i.size > unit) {
          int64_t al = i.size;
          Ref n = f.isnum(i.a) ? f.number(((f.num(i.a) + unit - 1) & -unit) + al - unit) : op(Add, W, i.a, f.number(al - 1));
          i.a = n;
          i.size = (uint8_t)unit;
          Ref to = i.to;
          i.to = f.newtmp(W);
          out.push_back(i);
          put(And, W, op(Add, W, i.to, f.number(al - 1)), f.number(-al), to);
          return;
        }
        break;
      case Blit: {
        i.size = aligned(i.a) && aligned(i.b) ? 4 : 1;
        if (i.aux <= (i.size == 4 ? 64 : 16)) break;
        call("memmove", W, 0, {{W, -1, i.b}, {W, -1, i.a}, {W, -1, f.number(i.aux)}});
        return;
      }
    }
    if (isfp(i.cls) && i.cls != None) {
      if (i.op == Store || i.op == Copy) i.a = bits(i.a, i.cls);
      i.cls = word(i.cls);
    }
    if (isfp(i.acls) && i.acls != None) i.acls = word(i.acls);
    out.push_back(i);
  }

  void run() {
    before.resize(f.blk.size());
    for (int32_t b : f.order) before[b] = f.blk[b].ins;
    std::vector<std::vector<Ins>> made(f.blk.size());
    for (int32_t bi : f.order) {
      Blk &b = f.blk[bi];
      out.clear();
      tls.clear();
      pair = Ins();
      if (bi == 0)   // mips: the copies of the aggregates whose addresses came
        for (Param &p : f.params) {
          if (p.env || !byref(p.type)) continue;
          const Type &t = m.types[p.type];
          Ref from = f.newtmp(W);
          known.emplace_back(from, t.align), known.emplace_back(p.r, t.align);
          Ins al, cp;
          al.op = Alloc, al.cls = al.acls = W, al.to = p.r, al.a = f.number(t.size), al.size = (uint8_t)std::min(std::max(t.align, 4u), 16u);
          cp.op = Blit, cp.a = from, cp.b = p.r, cp.aux = (int32_t)t.size;
          one(al), one(cp);
          p.r = from, p.type = -1, p.cls = W;
        }
      if (bi == 0 && m.opt.flen) {   // ... and the parameters that came as words are floats again
        Taken taken;
        if (f.rettype >= 0)
          if (const Type &t = m.types[f.rettype]; !rv32_floats(t, m.opt.flen) && (t.dark || t.size > 8)) taken.ni = 1;
        for (Param &p : f.params) {
          if (p.env || !to_words(p.cls, p.type, false, taken)) continue;
          const uint8_t c = p.cls;
          Ref from = f.newtmp(c == S ? W : L);
          if (c == S) put(Cast, S, from, 0, p.r).acls = W;
          else store_load(from, L, D, p.r);
          p.r = from, p.cls = c == S ? W : L, p.pair = c == D;
        }
      }
      // (what a phi behind it reads is made before the call that ends the block when that may go to a landing pad)
      auto phis = [&]() {
        b.succs([&](int32_t s) {
          for (Phi &p : f.blk[s].phi)
            for (size_t k = 0; k < p.blk.size(); k++)
              if (p.blk[k] == bi) p.arg[k] = thread(p.arg[k], p.cls);
        });
      };
      for (size_t k = 0; k < before[bi].size(); k++) {
        if (b.eh >= 0 && k + 1 == before[bi].size()) phis();
        one(before[bi][k]);
      }
      loc = b.loc;
      if (b.eh < 0) phis();
      if (b.jarg) b.jarg = b.jt == Jret && f.rettype < 0 ? thread(bits(b.jarg, f.ret), f.ret) : thread(b.jarg);
      made[bi] = out;
    }
    if (slot) {   // (in the entry block: a slot of the frame, not one more on each pass through a loop)
      Ins al;
      al.op = Alloc, al.cls = al.acls = W, al.to = slot, al.a = f.number(8), al.size = 8;
      made[0].insert(made[0].begin(), al);
    }
    for (int32_t bi : f.order) f.blk[bi].ins = std::move(made[bi]);
    for (Tmp &t : f.tmp) t.cls = word(t.cls);
    for (int32_t bi : f.order) {
      Blk &b = f.blk[bi];
      for (Phi &p : b.phi) {
        for (Ref &r : p.arg) r = bits(r, p.cls);
        p.cls = word(p.cls);
        f.tmp[p.to].blk = bi, f.tmp[p.to].ins = -1;
      }
      for (size_t k = 0; k < b.ins.size(); k++)
        if (Ref r = b.ins[k].to; r && b.ins[k].op != Nop) f.tmp[r].blk = bi, f.tmp[r].ins = (int32_t)k;
    }
    for (Param &p : f.params) p.cls = word(p.cls);
    f.ret = word(f.ret);
  }
};

}  // namespace

void libmul(Module &m, Fn &f) {
  for (int32_t bi : f.order) {
    Blk &b = f.blk[bi];
    std::vector<Ins> out;
    for (Ins i : b.ins) {
      const char *name = i.cls != W ? nullptr
                         : i.op == Mul ? "__mulsi3"
                         : i.op == Div ? "__divsi3"
                         : i.op == Rem ? "__modsi3"
                         : i.op == Udiv ? "__udivsi3"
                         : i.op == Urem ? "__umodsi3"
                                        : nullptr;
      if (!name) {
        out.push_back(i);
        continue;
      }
      if (i.op == Mul) {
        if (f.isnum(i.a)) std::swap(i.a, i.b);
        if (f.isnum(i.b))
          if (const uint32_t v = (uint32_t)f.num(i.b); v && !(v & (v - 1))) {
            i.op = Shl;
            i.b = f.number(__builtin_ctz(v));
            out.push_back(i);
            continue;
          }
      }
      Con c;
      c.sym = m.sym(name);
      CallInfo ci;
      ci.eh = EhNever;
      ci.args = {{W, -1, i.a}, {W, -1, i.b}};
      f.leaf = false;
      f.calls.push_back(std::move(ci));
      i.op = Call;
      i.a = f.addcon(c);
      i.b = 0;
      i.aux = (int32_t)f.calls.size() - 1;
      out.push_back(i);
    }
    b.ins = std::move(out);
    for (size_t k = 0; k < b.ins.size(); k++)
      if (Ref r = b.ins[k].to) f.tmp[r].blk = bi, f.tmp[r].ins = (int32_t)k;
  }
}

void soften(Module &m, Fn &f) { Soften(m, f).run(); }

}  // namespace cg
