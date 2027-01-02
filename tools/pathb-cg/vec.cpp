// The loop vectorizer: a counted loop whose body works on elements of arrays gets a loop of 16-byte vectors (-Y: 32) in front of it. The scalar
// loop stays and does what is left.
//
//   N:  jnz (i0 cc n), C, H
//   C:  the number of iterations, from i0 and n; vt = that, down to a multiple of the lanes; the tests for overlap; jnz .., Q, H
//   Q:  the values that do not change, in all lanes
//   V:  x = phi(x0, x2) ...; the body, on vectors; x2 = x + step * lanes; jnz (k2 != vt), V, R
//   R:  the sums of the lanes; jmp H, with the inductions behind the vt iterations
//   H:  the scalar loop
//
// A sum of floats without stores (-F) has two sums side by side, so that an add does not wait for the one before it:
//
//   Q:  ...; jnz (vt2 != 0), V2, M        vt2 = vt down to a multiple of two vectors
//   V2: V twice, the second copy with sums of its own; jnz (k2 != vt2), V2, M
//   M:  each pair of sums as one; jnz (vt != vt2), V, R
//   V:  the vector that is left, once; jmp R
//
// The number of iterations is known before the loop, so no comparison in it can overflow. The scalar arithmetic of the addresses is
// copied as it is, and only its step has to be known: an access is a vector's when its address goes on by the size of an element, back by it, or
// on by two of them. An index of 32 bits that is extended to 64 has to stay in its range, which C tests where the loop's own test does not say it.
// Two accesses of which one writes are at a known distance that keeps the order of the scalar loop, or compared in C.
//
// With AVX2 a load of 4 bytes at a computed place of a table (base + 4 * x, x computed from what the loop reads) is a gather. Its places
// are anywhere in the table, so the loop has no store, or the table is a variable of this file and C tests that no store is in it.
// A gather under a condition is none (all lanes are read).
//
// The body may have branches: it becomes one line of instructions (Item), each with the condition that it is under (Guard). A value is computed
// whatever its condition is, and chosen by masks where the ways meet. A store stays under its condition: other elements are not written, not even with
// what they had (another thread may write them, or they may be in memory that is only read). So there is one of a kind for both ways, or AVX2's
// with a mask. The same is true of loads, which could fault.
//
// A lane has the bytes of its class (W: 4), or 1 or 2 where the ranges of the values (Rng) say that the rest of the bits do not matter; the
// elements in memory may be smaller than that (narrows). A high half of a product is pmulh's (High). With values of two sizes in a
// loop the largest fill a vector, and the others are in the low part of one.
//
// 32-byte vectors (class Y) are in Q, V and R only (Blk::wide), whose instructions all are VEX ones. The end of R clears the high halves of
// the registers (Blk::zero), so the rest of the function can stay as it is: there is no call and no return with one that is not clear.
#include <algorithm>
#include <cstdio>

#include "ir.h"

namespace cg {
namespace {

struct Vectorizer {
  Fn &f;
  Options opt;         // (a copy: -Yd tries a loop with AVX2 and then without)
  bool gate = false;   // -Yd: the loop being made has vectors of 32 bytes, behind a test of __pathb_avx2
  explicit Vectorizer(Fn &fn, const Options &o) : f(fn), opt(o) {
    if (opt.neon) opt.avx = opt.rvv = true;   // (the operations are RVV's; what Advanced SIMD has none for is refused, see plan)
  }

  enum Kind : uint8_t { Out, Lin, Lane, Mask, Red };   // outside of the loop; steps by coef; an element; a comparison's; a reduction
  struct Info {
    Kind k = Out;
    bool flip = false;     // Mask: the lanes are the opposite
    uint8_t mw = 4;        // Mask: the bytes of a lane
    int64_t coef = 0;      // Lin
    int red = 0;
  };
  std::vector<Info> info;
  std::vector<char> in;    // the temporaries of the loop
  struct Ind {
    Ref phi, init;
    int64_t step;
    uint8_t cls;
    Ref x0 = 0, x = 0, x2 = 0, end = 0;
  };
  enum : uint8_t { RedMax = 200, RedMin, RedUmax, RedUmin };   // (operations of a reduction that are none of the IL's)
  struct Redn {
    Ref phi, init, latch;
    uint8_t op = Nop, cls;
    Ref v0 = 0, v = 0, end = 0;
  };
  // A condition: that of UP, and C (or not C); or one of ANY. The first one is always true.
  struct Guard {
    int up = 0;
    Ref c = 0;
    bool neg = false;
    std::vector<int> any;
  };
  struct Item {
    Ins i;
    int g = 0;             // its Guard
    int sel = -1, rel = 0; // a choice of i.a, where the Guard SEL is true (REL is, anyway), or i.b
    int red = -1;          // the reduction that i.a goes into
    int acc = -1;
    bool skip = false;     // (part of what HIGH makes at once)
    int high = -1;         // the high half of a product: highs
    Ref gather = 0;        // a load at computed places: of the address GATHER + 4 * i.a, i.a a lane of w (gathers)
    bool gsign = false;    // (which is extended with its sign)
  };
  struct Term {            // a part of an address: times V, or V extended from 32 bits (1: without its sign, 2: with it)
    Ref v;
    int ext;
    int64_t times;
    bool operator==(const Term &o) const { return v == o.v && ext == o.ext && times == o.times; }
    bool operator<(const Term &o) const { return v != o.v ? v < o.v : ext != o.ext ? ext < o.ext : times < o.times; }
  };
  struct Acc {
    Ref at, root;
    int64_t off, coef;
    int size;
    bool store;
    int g;
    std::vector<Term> sum = {};   // the address, but for OFF
    int64_t zero = 0;      // OFF of ROOT, which is the address of the first access with this sum
    int with = -1;         // the access of the other elements, of two in turn
    bool first = false;    // (it is the one behind it)
    int group = -1;        // of bytes that are each second, third or fourth one: groups
  };
  // Accesses of one kind (packed) that are a step apart at most: they are made together, with pshufb
  struct Group {
    std::vector<int> of;   // in the order of the body
    int low = 0;           // the one of the lowest address
    std::vector<Ref> got;  // of loads, the bytes at each distance from it
  };
  std::vector<Group> groups;
  struct Check {           // an index of 32 bits that has to stay in its range
    Ref r;
    int64_t coef;
    bool sign;
    Ref x = 0;             // r = x + c, where x stays in its range as well (0: another value)
    int64_t c = 0;
  };
  std::vector<Ind> ind;
  std::vector<Redn> red;
  std::vector<Acc> acc;
  std::vector<Guard> guards;
  std::vector<Item> items;
  std::vector<Check> checks;
  struct Off {             // X + c, of 32 bits, is not to wrap in the first iteration (nor then in a later one: Check)
    Ref x;
    int64_t c;
    bool sign;
  };
  std::vector<Off> offs;
  // With lanes of 2 bytes: ((x * c + round) >> 16) >> sh, less x with LESS, of an x that has 16 bits (UNS: without a sign).
  // With Y, in place of c: another value of 16 bits with the same sign.
  struct High {
    Ref x;
    int c, round, sh;
    bool uns, half, less;  // half: 0x8000 is added as well
    Ref y = 0;
    bool add = false;      // an inverse of 17 bits: (((x - h) >> 1) + h) >> sh, h the high half of x * c
  };
  std::vector<High> highs;
  struct Rng {             // the signed numbers that a w value can be
    int64_t lo = INT32_MIN, hi = INT32_MAX;
  };
  std::vector<Rng> rng;    // of the lanes
  std::vector<Rng> wide;   // and of those of l values, as l values
  std::vector<Ref> fixes;  // what does not change, but is made in H
  std::vector<int32_t> body;
  bool sgn = false, safe = false;   // safe: the first induction, extended as the loop's test compares it, does not leave its range
  int64_t step = 1;
  int nb = 4;              // the bytes of a w lane
  int vs = 16, vf = 4;     // the bytes of a vector, its lanes
  bool zmm = false;        // there are vectors of 64 bytes: all of them (vs 64), or those of 8 bytes (vs 32, and vf twice as many)
  int dir = 1;             // -1: the last iteration of a vector is in its first lane
  Ref first = 0;           // the induction that the loop's test is of
  Ref from = 0, bound = 0;

  const char *why = nullptr;   // the reason that the loop stays as it is (-R), and its place
  int32_t whyloc = 0;
  bool no(const char *w, int32_t l = 0) {
    if (!why) why = w, whyloc = l;
    return false;
  }

  Ins *def(Ref r) {
    if (r <= 0) return nullptr;
    Tmp &t = f.tmp[r];
    return t.ins >= 0 && t.blk >= 0 ? &f.blk[t.blk].ins[t.ins] : nullptr;
  }
  int width(uint8_t c) const { return c == W ? nb : c == S ? 4 : 8; }
  bool scalar(Ref r) { return r <= 0 || info[r].k == Lin || (info[r].k == Out && !in[r]); }
  int64_t coef(Ref r) { return r > 0 ? info[r].coef : 0; }
  // Is R what a lane operation of class C can take?
  bool operand(Ref r, uint8_t c) {
    if (r < 0) return f.isnum(r);
    if (r == 0) return false;
    const Info &i = info[r];
    if (i.k == Mask) return c == W;
    // (a w value in an operation of l: its high half is 0, or not read, as opt.cpp leaves it; widened() says whether that can be built)
    if (i.k == Lane) return f.tmp[r].cls == c || (c == W && f.tmp[r].cls == L) || (c == L && f.tmp[r].cls == W);
    if (i.k == Lin) return !isfp(c) && !isfp(f.tmp[r].cls) && (f.tmp[r].cls == c || c == W);
    return i.k == Out && !in[r] && isfp(f.tmp[r].cls) == isfp(c) && (f.tmp[r].cls == c || c == W);
  }
  bool access(Item &t, Ref at, uint8_t cls, int size, bool store) {
    if (acc.size() >= 256) return no("more than 256 accesses to memory", t.i.loc);
    if (at <= 0 || f.tmp[at].cls != L || info[at].k != Lin) return no("an address that does not go on by a constant (an index out of memory)", t.i.loc);
    int64_t c = info[at].coef;
    if (!c) return no(store ? "a store to one place" : "a load from one place, which the loop may write", t.i.loc);
    const bool bytes = size == 1 && c >= 2 && c <= 4 && opt.avx && !opt.rvv;   // each second, third or fourth byte
    if (!bytes && c != size && c != -size && (c != 2 * size || size != width(cls))) return no("an address that goes on by more than an element", t.i.loc);
    Acc a{at, at, 0, c, size, store, t.g};
    split(a, at, 1, 0);
    std::sort(a.sum.begin(), a.sum.end());
    a.zero = a.off;
    for (const Acc &b : acc)
      if (b.sum == a.sum && b.coef == a.coef) {
        a.root = b.root, a.zero = b.zero;
        break;
      }
    t.acc = (int)acc.size();
    acc.push_back(a);
    return true;
  }

  // What an address is in, where that is known: the alloc (its temporary), 0 a symbol, else -1. One operand of a sum that
  // is an address is the address, and no other one may be: so what is found in one of them is it. (Not what a parameter or a
  // load brings: that could be the number that is added.)
  Ref object(Ref r, int depth) {
    if (r < 0) return f.con[~r].sym >= 0 ? 0 : -1;
    const Ins *d = def(r);
    if (!d || depth > 4 || d->cls != L) return -1;
    if (d->op == Alloc) return r;
    if (d->op == Copy) return object(d->a, depth + 1);
    if (d->op != Add) return -1;
    const Ref a = object(d->a, depth + 1);
    return a >= 0 ? a : object(d->b, depth + 1);
  }
  Ref object(const Acc &a) {
    for (const Term &t : a.sum)
      if (!t.ext && t.times == 1)
        if (const Ref x = object(t.v, 0); x >= 0) return x;
    return -1;
  }
  // What is computed from which alloc, and which allocs' addresses go anywhere else than into the address of a load or a
  // store: into memory, a call, a phi, a jump, other arithmetic than the sums with one address. An alloc that does not is
  // private: nothing that is not computed from it (by those sums and copies) points into it.
  void privates(std::vector<Ref> &of, std::vector<char> &gone) const {
    of.assign(f.tmp.size(), 0), gone.assign(f.tmp.size(), 0);
    auto from = [&](Ref r) { return r > 0 ? of[r] : 0; };
    auto esc = [&](Ref r) { if (from(r)) gone[from(r)] = 1; };
    for (int32_t bi : f.order)   // (a definition is before its uses, but for a phi's, and those end the privacy)
      for (const Ins &i : f.blk[bi].ins) {
        switch (i.op) {
          case Nop: continue;
          case Alloc: of[i.to] = i.to; esc(i.a); continue;
          case Copy:
            if (i.cls == L) of[i.to] = from(i.a); else esc(i.a);
            continue;
          case Add: case Sub:
            if (i.cls == L && !(from(i.a) && from(i.b)) && !(i.op == Sub && from(i.b))) of[i.to] = from(i.a) ? from(i.a) : from(i.b);
            else esc(i.a), esc(i.b);
            continue;
          case Load: continue;
          case Store: esc(i.a); continue;
          case Call:
            for (const Arg &a : f.calls[i.aux].args) esc(a.r);
            esc(f.calls[i.aux].env);
            break;
          default: break;
        }
        esc(i.a), esc(i.b);
        if (i.op == Select) esc((Ref)i.aux);
        if (i.op == Vec || i.op == Maskload || i.op == Maskstore) esc((Ref)i.aux);
      }
    for (int32_t bi : f.order) {
      esc(f.blk[bi].jarg);
      for (const Phi &p : f.blk[bi].phi)
        for (Ref r : p.arg) esc(r);
    }
  }
  // An alloc is apart from another one and from a symbol's object, and a private one from all but what is computed from it.
  bool apart(const Acc &a, const Acc &b) {
    const Ref x = object(a), y = object(b);
    if (x >= 0 && y >= 0 && x != y) return true;
    if (of.empty()) privates(of, gone);
    const Ref p = a.at > 0 && (size_t)a.at < of.size() ? of[a.at] : 0, q = b.at > 0 && (size_t)b.at < of.size() ? of[b.at] : 0;
    return p != q && ((p && !gone[p]) || (q && !gone[q]));
  }
  std::vector<Ref> of;       // privates(), made when the first pair of a loop is asked for
  std::vector<char> gone;

  // Adds R * TIMES to the parts of A.
  void split(Acc &a, Ref r, int64_t times, int depth) {
    if (r < 0 && f.isnum(r)) {
      a.off += f.num(r) * times;
      return;
    }
    const Ins *d = r > 0 && in[r] ? def(r) : nullptr;
    if (d && d->cls == L && depth < 8) {
      const bool num = f.isnum(d->b);
      if (d->op == Add || d->op == Sub) return split(a, d->a, times, depth + 1), split(a, d->b, d->op == Sub ? -times : times, depth + 1);
      if ((d->op == Mul || d->op == Shl) && num && (d->op == Mul || (uint64_t)f.num(d->b) < 32)) {
        int64_t m;
        if (!__builtin_mul_overflow(times, d->op == Mul ? f.num(d->b) : (int64_t)1 << f.num(d->b), &m)) return split(a, d->a, m, depth + 1);
      }
      if (d->op == Ext && d->size == 4 && d->a > 0) {   // x + c, when that does not wrap, is x and c
        Ref x = d->a;
        const Ins *e = in[x] ? def(x) : nullptr;
        if (e && (e->op == Add || e->op == Sub) && e->cls == W && e->a > 0 && f.tmp[e->a].cls == W && f.isnum(e->b)) {
          int64_t c = (int32_t)f.num(e->b);
          if (e->op == Sub) c = -c;
          if (info[e->a].k == Lin && ranged(e->a, d->sign) && begins(e->a, c, d->sign)) a.off += c * times, x = e->a;
        }
        return a.sum.push_back({x, d->sign ? 2 : 1, times});
      }
    }
    a.sum.push_back({r, 0, times});
  }
  // Is R, extended, the first induction as the vector loop has it? (No value of that is negative when the first one, or the last, is not.)
  bool counts(Ref r, bool sign) const {
    return r == first && safe && (sign == sgn || (sgn && f.isnum(step > 0 ? from : bound) && (int32_t)f.num(step > 0 ? from : bound) >= 0));
  }
  // X + c does not wrap in the first iteration, or C tests that. (X does not leave its range, so what is between X and another X + c' that
  // does not wrap is fine as well: for each X there is one test on each side.)
  bool begins(Ref x, int64_t c, bool sign) {
    const int64_t k = coef(x);
    if ((c < 0 ? -c : c) <= (k < 0 ? -k : k)) return true;   // (the other iterations show it)
    for (Off &o : offs)
      if (o.x == x && o.sign == sign && (o.c < 0) == (c < 0)) {
        o.c = c < 0 ? std::min(c, o.c) : std::max(c, o.c);
        return true;
      }
    if (offs.size() >= 4) return false;
    offs.push_back({x, c, sign});
    return true;
  }
  // The 32-bit value R, extended, steps by its coef in all of the vector loop: is that known, or can C test it?
  bool ranged(Ref r, bool sign) {
    if (counts(r, sign)) return true;
    for (const Check &c : checks)
      if (c.r == r && c.sign == sign) return true;
    const int64_t v = info[r].coef;
    if (const Ins *d = in[r] ? def(r) : nullptr; d && (d->op == Add || d->op == Sub) && d->cls == W && d->a > 0 && f.tmp[d->a].cls == W && info[d->a].k == Lin && f.isnum(d->b)) {
      const int64_t c = d->op == Sub ? -(int64_t)(int32_t)f.num(d->b) : (int32_t)f.num(d->b);
      if (c && ranged(d->a, sign) && begins(d->a, c, sign)) {
        for (Check &o : checks)
          if (o.x == d->a && o.sign == sign && (o.c < 0) == (c < 0)) {
            if (c < 0 ? c < o.c : c > o.c) o.r = r, o.c = c;
            return true;
          }
        if (checks.size() >= 4) return no("too many 32-bit indexes that could wrap");
        checks.push_back({r, v, sign, d->a, c});
        return true;
      }
    }
    if (v != (int32_t)v || checks.size() >= 4) return no("too many 32-bit indexes that could wrap");
    checks.push_back({r, v, sign});
    return true;
  }

  // R = an operation on scalars whose value steps by a constant?
  bool linear(const Ins &i) {
    if (i.op == Select || isfp(i.cls) || !scalar(i.a) || !scalar(i.b)) return false;
    int64_t a = coef(i.a), b = coef(i.b), v = 0;
    bool nb = f.isnum(i.b), ok = false;
    switch (i.op) {
      case Add: ok = !__builtin_add_overflow(a, b, &v); break;
      case Sub: ok = !__builtin_sub_overflow(a, b, &v); break;
      case Mul: ok = nb && !__builtin_mul_overflow(a, f.num(i.b), &v); break;
      case Shl: ok = nb && (uint64_t)f.num(i.b) < 32 && !__builtin_mul_overflow(a, (int64_t)1 << f.num(i.b), &v); break;
      case Ext:
        v = a;
        if (i.size != 4 || i.a <= 0) break;
        ok = true;
        if (i.cls == W || info[i.a].k == Out) break;
        if (!ranged(i.a, i.sign)) return false;
        break;
    }
    // (an l value that a w operation takes part in: its low half steps by the same, but no address can come from it)
    if (ok && i.cls == L && i.op != Ext)
      for (Ref r : {i.a, i.b})
        if (r > 0 && f.tmp[r].cls != L) ok = false;
    return ok && set(i.to, v);
  }
  bool set(Ref to, int64_t v) {
    info[to].k = Lin;
    info[to].coef = v;
    return true;
  }
  bool classify(Item &t) {
    const Ins &i = t.i;
    if (t.red >= 0) return operand(i.a, i.cls);
    if (i.op == Load) {
      if (i.to <= 0) return false;
      info[i.to].k = Lane;
      if (t.gather) return i.a > 0 && info[i.a].k == Lane && operand(i.a, W);
      return (i.cls == L || i.cls == D || i.size <= 4) && access(t, i.a, i.cls, i.size, false);
    }
    if (i.op == Store) return i.cls < X && operand(i.a, i.size == 8 && !isfp(i.cls) ? (uint8_t)L : i.cls) && access(t, i.b, i.cls, i.size, true);
    if (i.to <= 0) return false;
    if (t.sel < 0 && linear(i)) return true;
    Info &r = info[i.to];
    r.k = Lane;
    switch (i.op) {
      case Mul:
        if (i.cls == L && opt.rvv) return false;
        // fall through
      case Add: case Sub: return operand(i.a, i.cls) && operand(i.b, i.cls);
      case Div: return isfp(i.cls) && operand(i.a, i.cls) && operand(i.b, i.cls);
      case And: case Or: case Xor: return !isfp(i.cls) && operand(i.a, i.cls) && operand(i.b, i.cls);
      case Neg: return operand(i.a, i.cls);
      case Sar:
        if (i.cls == L && opt.rvv) return false;
        // fall through
      case Shl: case Shr: return operand(i.a, i.cls) && f.isnum(i.b);
      case Cast: return width(i.acls) == width(i.cls) && operand(i.a, i.acls);
      case Ext: return operand(i.a, W);
      case Sitof: return i.acls == W && operand(i.a, W);
      case Ftosi: return i.cls == W && operand(i.a, i.acls);
      case Exts: return operand(i.a, S);
      case Truncd: return operand(i.a, D);
      case Fsqrt: case Fround: return operand(i.a, i.cls);
      case Fmin: case Fmax: return operand(i.a, i.cls) && operand(i.b, i.cls);
      case Cmp:
        r.k = Mask;
        r.mw = (uint8_t)width(i.acls);
        r.flip = !isfp(i.acls) && (i.cc == CcNE || i.cc == CcGE || i.cc == CcLE || i.cc == CcAE || i.cc == CcBE);
        return (i.acls != L || opt.avx) && operand(i.a, i.acls) && operand(i.b, i.acls);
      case Select:
        if (t.sel < 0 && !operand(i.aux, W)) return false;
        return operand(i.a, i.cls) && operand(i.b, i.cls);
    }
    return false;
  }

  // ---- what the values can be

  // ---- what the l values can be, for the products and shifts of their vectors

  static Rng any64() { return {INT64_MIN, INT64_MAX}; }
  static Rng fits64(__int128 lo, __int128 hi) { return lo < INT64_MIN || hi > INT64_MAX ? any64() : Rng{(int64_t)lo, (int64_t)hi}; }   // (else it may wrap)
  Rng extended(const Ins &i) {   // Ext to l
    const Rng a = range(i.a);
    const int64_t top = 1ll << (8 * i.size);
    const Rng t = i.sign ? Rng{-(top / 2), top / 2 - 1} : Rng{0, top - 1};
    return a.lo >= t.lo && a.hi <= t.hi ? a : t;
  }
  static Rng loaded64(const Ins &i) {   // a load into an l of fewer than 8 bytes: what those bytes, so extended, can be
    if (i.size < 1 || i.size > 4) return any64();
    const int64_t top = 1ll << (8 * i.size);
    return i.sign ? Rng{-(top / 2), top / 2 - 1} : Rng{0, top - 1};
  }
  Rng range64(Ref r) {
    if (r < 0) return f.isnum(r) ? Rng{f.num(r), f.num(r)} : any64();
    if (r == 0) return any64();
    if (info[r].k == Lane && f.tmp[r].cls == L) return wide[(size_t)r];
    const Ins *d = info[r].k == Lin ? nullptr : def(r);
    if (d && d->op == Load && d->cls == L) return loaded64(*d);
    return d && d->op == Ext && d->cls == L && d->size <= 4 ? extended(*d) : any64();
  }
  Rng wider(const Ins &i) {
    if (i.op == Ext) return i.size <= 4 ? extended(i) : any64();
    if (i.op == Load && i.cls == L) return loaded64(i);
    if (i.op != Add && i.op != Sub && i.op != Neg && i.op != Mul && i.op != And && i.op != Shl && i.op != Shr && i.op != Sar && i.op != Select) return any64();
    const Rng a = range64(i.a), b = i.b ? range64(i.b) : any64();
    const int k = f.isnum(i.b) ? (int)(f.num(i.b) & 63) : -1;
    switch (i.op) {
      case Add: return fits64((__int128)a.lo + b.lo, (__int128)a.hi + b.hi);
      case Sub: return fits64((__int128)a.lo - b.hi, (__int128)a.hi - b.lo);
      case Neg: return fits64(-(__int128)a.hi, -(__int128)a.lo);
      case Mul: {
        const __int128 p[4] = {(__int128)a.lo * b.lo, (__int128)a.lo * b.hi, (__int128)a.hi * b.lo, (__int128)a.hi * b.hi};
        return fits64(*std::min_element(p, p + 4), *std::max_element(p, p + 4));
      }
      case And:   // (a mask of bits from 0 up leaves no more than it has)
        if (a.lo >= 0 || b.lo >= 0) return {0, a.lo < 0 ? b.hi : b.lo < 0 ? a.hi : std::min(a.hi, b.hi)};
        return any64();
      case Shl: return k < 0 || k > 62 ? any64() : fits64((__int128)a.lo * ((__int128)1 << k), (__int128)a.hi * ((__int128)1 << k));
      case Shr: return k < 0 ? any64() : a.lo >= 0 ? Rng{a.lo >> k, a.hi >> k} : k ? Rng{0, (int64_t)(UINT64_MAX >> k)} : a;
      case Sar: return k < 0 ? any64() : Rng{a.lo >> k, a.hi >> k};
      case Select: return {std::min(a.lo, b.lo), std::max(a.hi, b.hi)};
      default: return any64();
    }
  }
  // Which 32-bit numbers it is one of: 1 those with a sign, 2 those without.
  int half(Ref r) {
    const Rng q = range64(r);
    return (q.lo >= INT32_MIN && q.hi <= INT32_MAX ? 1 : 0) | (q.lo >= 0 && q.hi <= (int64_t)UINT32_MAX ? 2 : 0);
  }
  static Rng clip(int64_t lo, int64_t hi) { return lo < INT32_MIN || hi > INT32_MAX ? Rng() : Rng{lo, hi}; }
  Rng range(Ref r, int depth = 0) {
    if (f.isnum(r)) return {(int32_t)f.num(r), (int32_t)f.num(r)};
    if (r <= 0 || depth > 6) return Rng();
    if (info[r].k == Mask) return {0, 1};
    if (info[r].k == Lane) return rng[(size_t)r];
    const Ins *d = info[r].k == Out && !in[r] && f.tmp[r].cls == W ? def(r) : nullptr;
    return d ? result(*d, depth + 1) : Rng();
  }
  Rng result(const Ins &i, int depth = 0) {
    if (i.op == Load && i.size < 4) return i.sign ? Rng{-(1 << (8 * i.size - 1)), (1 << (8 * i.size - 1)) - 1} : Rng{0, (1 << (8 * i.size)) - 1};
    if (i.op == Cmp) return {0, 1};
    if (i.cls != W) return Rng();
    const Rng a = range(i.a, depth), b = i.op == Select || (i.b && i.op != Load && i.op != Call) ? range(i.b, depth) : Rng();
    const int64_t k = f.isnum(i.b) ? f.num(i.b) & 31 : 0;
    auto bits = [](int64_t x) {   // the numbers from 0 up with the bits of x
      int64_t m = 1;
      while (m <= x) m *= 2;
      return m - 1;
    };
    switch (i.op) {
      case Copy: return i.a > 0 && f.tmp[i.a].cls != W ? Rng() : a;
      case Add: return clip(a.lo + b.lo, a.hi + b.hi);
      case Sub: return clip(a.lo - b.hi, a.hi - b.lo);
      case Neg: return clip(-a.hi, -a.lo);
      case Mul: {
        const int64_t p[4] = {a.lo * b.lo, a.lo * b.hi, a.hi * b.lo, a.hi * b.hi};
        return clip(*std::min_element(p, p + 4), *std::max_element(p, p + 4));
      }
      case Shl: return f.isnum(i.b) ? clip(a.lo * (1ll << k), a.hi * (1ll << k)) : Rng();
      case Sar: return f.isnum(i.b) ? Rng{a.lo >> k, a.hi >> k} : Rng();
      case Shr: return !f.isnum(i.b) ? Rng() : a.lo >= 0 ? Rng{a.lo >> k, a.hi >> k} : k ? Rng{0, 0xffffffffll >> k} : a;
      case And:
        if (a.lo >= 0 || b.lo >= 0) return {0, a.lo < 0 ? b.hi : b.lo < 0 ? a.hi : std::min(a.hi, b.hi)};
        return {-bits(std::max(-a.lo, -b.lo)) - 1, bits(std::max({a.hi, b.hi, (int64_t)0}))};
      case Or: case Xor: {
        if (a.lo >= 0 && b.lo >= 0) return {0, bits(std::max(a.hi, b.hi))};
        const int64_t m = bits(std::max({a.hi, b.hi, -a.lo - 1, -b.lo - 1}));
        return {-m - 1, m};
      }
      case Ext: {
        if (i.size == 4) return a;
        const Rng t = i.sign ? Rng{-(1 << (8 * i.size - 1)), (1 << (8 * i.size - 1)) - 1} : Rng{0, (1 << (8 * i.size)) - 1};
        return a.lo >= t.lo && a.hi <= t.hi ? a : t;
      }
    }
    return Rng();
  }
  // Is T the larger or the smaller one of A and B? 0 max, 1 min, + 2: as numbers without a sign; else -1.
  int picks(const Item &t, Ref &a, Ref &b) {
    if (t.i.op != Select || t.i.cls != W) return -1;
    Ref c = t.i.aux;
    bool neg = false;
    if (t.sel >= 0) {
      const Guard &g = guards[(size_t)t.sel];
      if (!t.sel || !g.any.empty() || g.up != t.rel) return -1;
      c = g.c, neg = g.neg;
    }
    if (c <= 0 || info[c].k != Mask) return -1;
    const Ins *d = def(c);
    if (!d || d->op != Cmp || d->acls != W) return -1;
    uint8_t cc = neg ? invert(d->cc) : d->cc;
    if (t.i.a == d->b && t.i.b == d->a) cc = invert(cc);
    else if (t.i.a != d->a || t.i.b != d->b) return -1;
    a = d->a, b = d->b;
    switch (cc) {
      case CcG: case CcGE: return 0;
      case CcL: case CcLE: return 1;
      case CcA: case CcAE: return 2;
      case CcB: case CcBE: return 3;
    }
    return -1;
  }
  void ranges() {
    rng.assign(f.tmp.size(), Rng());
    wide.assign(f.tmp.size(), any64());
    for (const Item &t : items) ranged(t);
  }
  void ranged(const Item &t) {
    const Ref to = t.i.to;
    if (t.red >= 0 || to <= 0 || info[to].k != Lane) return;
    if (f.tmp[to].cls == L) return void(wide[to] = wider(t.i));
    if (f.tmp[to].cls != W) return;
    if (t.i.op != Select) return void(rng[to] = result(t.i));
    const Rng x = range(t.i.a), y = range(t.i.b);
    rng[to] = {std::min(x.lo, y.lo), std::max(x.hi, y.hi)};
    Ref a, b;
    const int k = picks(t, a, b);
    if (k == 0 || (k == 2 && x.lo >= 0 && y.lo >= 0)) rng[to].lo = std::max(x.lo, y.lo);
    else if (k == 1 || (k == 3 && x.lo >= 0 && y.lo >= 0)) rng[to].hi = std::min(x.hi, y.hi);
  }
  static bool within(Rng r, int z, bool sign) { return sign ? r.lo >= -(1ll << (8 * z - 1)) && r.hi < 1ll << (8 * z - 1) : r.lo >= 0 && r.hi < 1ll << (8 * z); }
  // Products and signed shifts of l values are of vectors with AVX2 only (two lanes are no gain).
  bool wides() {
    for (const Item &t : items)
      if ((t.i.op == Mul || t.i.op == Sar) && t.i.cls == L && info[t.i.to].k == Lane && !opt.avx) return false;
    return true;
  }
  // The signed shifts of l values by 32 places or less whose results are only read for their low 32 bits: there a shift without a sign gives
  // the same, and AVX2 has that one. Not a result that is extended again (`kept` takes its lane as it is).
  std::vector<char> lowly;
  void lows() {
    lowly.assign(f.tmp.size(), 0);
    if (nb != 4 || opt.avx512 || opt.rvv) return;
    for (const Item &t : items)
      if (t.i.op == Sar && t.i.cls == L && t.i.to > 0 && info[t.i.to].k == Lane && f.isnum(t.i.b) && (f.num(t.i.b) & 63) <= 32) lowly[(size_t)t.i.to] = 1;
    for (const Item &t : items) {
      const Ins &i = t.i;
      auto full = [&](Ref r) { if (r > 0) lowly[(size_t)r] = 0; };
      if (i.op == Store) {
        if (i.size > 4) full(i.a);
        continue;
      }
      if (t.red >= 0 && red[(size_t)t.red].cls != W) full(i.a);
      if (i.op == Cmp ? i.acls == W : i.cls == W && (i.op == Add || i.op == Sub || i.op == Mul || i.op == And || i.op == Or || i.op == Xor || i.op == Neg || i.op == Shl || i.op == Shr || i.op == Sar || i.op == Select)) continue;
      full(i.a), full(i.b);
      if (i.op == Select) full((Ref)i.aux);
    }
  }
  // Is the extension of R's low 32 bits R itself? (Then its lane is the result, with nothing to take apart and extend.)
  bool kept(const Ins &i) {
    if (nb != 4 || i.size != 4 || width(i.cls) != 8 || i.a <= 0 || info[i.a].k != Lane || f.tmp[i.a].cls != L) return false;
    const Rng q = range64(i.a);
    return i.sign ? q.lo >= INT32_MIN && q.hi <= INT32_MAX : q.lo >= 0 && q.hi <= (int64_t)UINT32_MAX;
  }
  // T = (x * c + r) >> k of w values, k from 16 up, as High.
  bool rounded(Item &t) {
    const Ins &i = t.i;
    const int k = (int)(f.num(i.b) & 31);
    const Ins *p = i.a > 0 && in[i.a] ? def(i.a) : nullptr;
    int64_t r = 0;
    if (k < 16 || !p) return false;
    if (p->op == Add && f.isnum(p->b)) r = (int32_t)f.num(p->b), p = p->a > 0 && in[p->a] ? def(p->a) : nullptr;
    if (!p || p->op != Mul || p->cls != W) return false;
    if (!f.isnum(p->b)) {
      // x * y of two values of 16 bits, one of them of each lane: the same pmulh, with no rounding but of whole high halves
      const Ref x = p->a, y = p->b;
      if (x <= 0 || y <= 0 || (info[x].k != Lane && info[y].k != Lane)) return false;
      for (Ref v : {x, y})
        if (info[v].k != Lane && info[v].k != Out) return false;
      const Rng a = range(x), b = range(y);
      const bool uns = within(a, 2, false) && within(b, 2, false);
      if (!uns && !(within(a, 2, true) && within(b, 2, true))) return false;
      const int64_t ends[] = {a.lo * b.lo, a.lo * b.hi, a.hi * b.lo, a.hi * b.hi};
      const int64_t lo = *std::min_element(ends, ends + 4), hi = *std::max_element(ends, ends + 4);
      if (lo < INT32_MIN || hi > INT32_MAX || lo + r < INT32_MIN || hi + r > INT32_MAX || (i.op == Shr && lo + r < 0) || (r & 0xffff) != 0) return false;
      t.high = (int)highs.size();
      highs.push_back({x, 0, (int)(r >> 16), k - 16, uns, false, false, y});
      return true;
    }
    if (p->a <= 0 || info[p->a].k != Lane) return false;
    const int64_t c = (int32_t)f.num(p->b);
    const Rng x = range(p->a);
    const bool uns = within(x, 2, false) && c >= 0 && c < 65536;
    if (!uns && !(within(x, 2, true) && c >= -32768 && c < 32768)) return false;
    const int64_t lo = std::min(x.lo * c, x.hi * c), hi = std::max(x.lo * c, x.hi * c);
    if (lo < INT32_MIN || hi > INT32_MAX || lo + r < INT32_MIN || hi + r > INT32_MAX || (i.op == Shr && lo + r < 0)) return false;
    if ((r & 0xffff) != 0 && (r & 0xffff) != 0x8000) return false;
    t.high = (int)highs.size();
    highs.push_back({p->a, (int)c, (int)(r >> 16), k - 16, uns, (r & 0xffff) != 0, false});
    return true;
  }
  // T = the high half, shifted, of x * M as a l value, M an inverse (Opt::divide), for the x that there are: with an inverse of 16 bits.
  bool divided(Item &t) {
    const Ins &i = t.i;
    const int64_t k = f.isnum(i.b) ? f.num(i.b) & 63 : 0;
    const Ins *p = i.a > 0 && in[i.a] ? def(i.a) : nullptr;
    if (k < 32 || k > 48 || !p || p->op != Mul || p->cls != L || !f.isnum(p->b) || p->a <= 0) return false;
    const Ins *e = in[p->a] ? def(p->a) : nullptr;
    // x is the extension's argument, or the w value itself where promote() and simplify took the extension away (bit31 is known clear)
    const Ref of = f.tmp[p->a].cls == W ? p->a : e && e->op == Ext && e->size == 4 ? e->a : 0;
    if (of <= 0 || info[of].k != Lane) return false;
    const Rng x = range(of);
    if (!within(x, 2, false)) return false;
    const int64_t M = f.num(p->b);
    if (M != (int32_t)M && M != (int64_t)(uint32_t)M) return false;
    const bool less = M < 0;       // (M - 2^32: the program adds x to that)
    if (less && k != 32) return false;
    const uint64_t m = (uint32_t)M;
    for (int s = 0; s < 8; s++) {
      const uint64_t c = (uint64_t)((((unsigned __int128)m << (16 + s)) + ((unsigned __int128)1 << k) - 1) >> k);
      if (c > 65535) break;
      bool same = true;
      for (uint64_t v = (uint64_t)x.lo; same && v <= (uint64_t)x.hi; v++) same = (v * c >> 16 >> s) == v * m >> k;
      if (!same) continue;
      t.high = (int)highs.size();
      highs.push_back({of, (int)c, 0, s, true, false, less});
      const int64_t lo = (int64_t)((uint64_t)x.lo * m >> k), hi = (int64_t)((uint64_t)x.hi * m >> k);
      rng[i.to] = less ? Rng{-x.hi, 0} : Rng{lo, hi};
      return true;
    }
    // one of 17 bits (x / 49 of all x): its upper bit is added
    for (int s = 0; !less && s < 16; s++) {
      const uint64_t c = (uint64_t)((((unsigned __int128)m << (17 + s)) + ((unsigned __int128)1 << k) - 1) >> k);
      if (c >= 131072) break;
      if (c < 65536) continue;
      bool same = true;
      for (uint64_t v = (uint64_t)x.lo; same && v <= (uint64_t)x.hi; v++) {
        const uint64_t h = v * (c - 65536) >> 16;
        same = (((v - h) >> 1) + h) >> s == v * m >> k;
      }
      if (!same) continue;
      t.high = (int)highs.size();
      highs.push_back({of, (int)(c - 65536), 0, s, true, false, false, 0, true});
      rng[i.to] = Rng{(int64_t)((uint64_t)x.lo * m >> k), (int64_t)((uint64_t)x.hi * m >> k)};
      return true;
    }
    return false;
  }
  // Is a lane of w an operand of an operation of l that stays one? (There is no vector of 8 bytes made of it; the two bytes of `divided` need none.)
  bool widened() const {
    for (const Item &t : items) {
      const Ins &i = t.i;
      if (i.cls != L || i.to <= 0 || (i.op != Add && i.op != Sub && i.op != Mul && i.op != And && i.op != Or && i.op != Xor && i.op != Sar && i.op != Shr && i.op != Shl && i.op != Neg && i.op != Select) || info[i.to].k == Lin) continue;
      for (Ref r : {i.a, i.b})
        if (r > 0 && info[r].k == Lane && f.tmp[r].cls == W) return true;
    }
    return false;
  }
  // Can the w lanes have Z bytes (1 or 2)? A lane has the low bits of its value. What needs more of them (comparisons, shifts to the right) is
  // possible where the value's range shows that they say all.
  bool narrows(int z) {
    highs.clear();
    for (Item &t : items) t.skip = false, t.high = -1;
    if (z == 4) return !widened() && wides();
    if (opt.rvv || !red.empty()) return false;
    bool any = false;
    std::vector<char> gone(f.tmp.size(), 0);   // l values: without a vector
    for (Item &t : items) {
      const Ins &i = t.i;
      if (i.to > 0 && info[i.to].k == Lin) continue;
      ranged(t);   // (what divided found out says more)
      if (t.gather) return false;
      if (t.acc >= 0) {
        if (i.size > z || i.cls != W) return false;
        any = true;
      }
      if (i.op == Load) continue;
      for (Ref r : {i.a, i.op == Store ? 0 : i.b, i.op == Select && t.sel < 0 ? (Ref)i.aux : 0})
        if (r > 0 && (info[r].k == Lin || (gone[r] && i.cls != L) || (i.cls == L && f.tmp[r].cls == L && !gone[r]))) return false;
      if (i.cls == L) {
        if (z != 2) return false;
        if (i.op == Ext || i.op == Mul) {
          t.skip = gone[i.to] = true;
          continue;
        }
        if ((i.op != Shr && i.op != Sar) || !divided(t)) return false;
        continue;
      }
      if (i.op != Store && i.cls != W) return false;
      const Rng a = range(i.a);
      switch (i.op) {
        case Store: case Add: case Sub: case And: case Or: case Xor: case Neg: break;
        case Mul: if (z != 2) return false; break;
        case Shl: if (z != 2 || (uint64_t)f.num(i.b) > 15) return false; break;
        case Shr: case Sar:
          if (z != 2) return false;
          if ((f.num(i.b) & 31) < 16 && (within(a, 2, false) || (i.op == Sar && within(a, 2, true)))) break;
          // every value is shifted out (the sign bit of x / c): a lane shifted by 16 places or more is 0 too
          if ((f.num(i.b) & 31) >= 16 && within(a, 2, false) && f.num(i.b) >= 0) break;
          // every value is shifted out (the sign bit of x / c): a lane shifted by 16 places or more is 0 too
          if ((f.num(i.b) & 31) >= 16 && within(a, 2, false) && f.num(i.b) >= 0) break;
          if (!rounded(t)) return false;
          break;
        case Ext: break;
        case Cmp: {
          const Rng b = range(i.b);
          if (i.acls != W) return false;
          if ((i.cc == CcA || i.cc == CcAE || i.cc == CcB || i.cc == CcBE) && (a.lo < 0 || b.lo < 0)) return false;
          if (!(within(a, z, true) && within(b, z, true)) && !(within(a, z, false) && within(b, z, false))) return false;
          break;
        }
        case Select: {
          if (t.sel < 0 && i.aux > 0 && info[i.aux].k != Mask && !tested(i.aux, z)) return false;
          break;
        }
        default: return false;
      }
    }
    for (const Guard &g : guards)
      if (g.c && (g.c < 0 || info[g.c].k != Mask) && !tested(g.c, z)) return false;
    return any;
  }
  bool tested(Ref r, int z) {   // do Z bytes of R say whether it is 0?
    if (r > 0 && info[r].k == Lin) return false;
    const Rng x = range(r);
    return within(x, z, true) || within(x, z, false);
  }

  // ---- the body as a line

  int edge(int32_t p, int32_t b, const std::vector<int> &of) {   // the condition of the way from P to B
    const Blk &k = f.blk[p];
    if (k.jt != Jnz) return of[p];
    Guard g;
    g.up = of[p];
    g.c = k.jarg;
    g.neg = k.s2 == b;
    for (size_t i = 1; i < guards.size(); i++)
      if (guards[i].any.empty() && guards[i].up == g.up && guards[i].c == g.c && guards[i].neg == g.neg) return (int)i;
    guards.push_back(g);
    return (int)guards.size() - 1;
  }
  Ref fresh(uint8_t cls) {
    Ref r = f.newtmp(cls);
    info.emplace_back();
    in.push_back(1);
    return r;
  }
  // The number that changes nothing in the reduction D.
  Ref neutral(const Redn &d) { return f.number(d.op == And ? -1 : d.cls == S ? (int64_t)0x80000000ll : d.cls == D ? INT64_MIN : 0); }

  // Fills items: the instructions of the body's blocks (which are in the order of their ways), T the last.
  bool flatten(int32_t H, int32_t T) {
    guards.assign(1, Guard());
    items.clear();
    std::vector<int> of(f.blk.size(), -1);
    std::vector<std::vector<Ref>> cur(f.blk.size());   // the reductions' values at the end of each block
    std::vector<int> isred(f.tmp.size(), -1), uses(f.tmp.size(), 0);
    auto redof = [&](Ref r) { return r > 0 && r < (Ref)isred.size() ? isred[r] : -1; };
    for (size_t k = 0; k < red.size(); k++) isred[red[k].phi] = (int)k;
    for (int32_t b : body) {
      for (const Phi &p : f.blk[b].phi)
        for (Ref r : p.arg)
          if (r > 0) uses[r]++;
      for (const Ins &i : f.blk[b].ins) {
        if (i.op == Nop) continue;
        for (Ref r : {i.a, i.b, i.op == Select ? (Ref)i.aux : 0})
          if (r > 0) uses[r]++;
      }
      if (f.blk[b].jarg > 0) uses[f.blk[b].jarg]++;
    }
    for (const Phi &p : f.blk[H].phi)
      for (Ref r : p.arg)
        if (r > 0) uses[r]++;
    struct Pick {   // a comparison of a reduction's value
      Ref to, x;
      int k;
      uint8_t cc;
    };
    std::vector<Pick> picks;
    for (int32_t b : body) {
      const Blk &k = f.blk[b];
      std::vector<Ref> &c = cur[b];
      std::vector<int> ways;
      std::vector<size_t> pred;
      int rel = 0;
      if (k.pred.size() == 1) {
        if (k.pred[0] == H) {
          of[b] = 0;
          for (const Redn &d : red) c.push_back(d.phi);
        } else
          of[b] = edge(k.pred[0], b, of), c = cur[k.pred[0]];
        if (!k.phi.empty()) return false;
      } else {
        for (int32_t p : k.pred) ways.push_back(edge(p, b, of));
        // where all ways from its dominator lead here, it is under the condition of that
        rel = of[k.idom];
        std::vector<char> seen(f.blk.size(), 0);
        seen[b] = 1;
        bool past = false;
        auto walk = [&](auto &&self, int32_t x) -> void {
          if (seen[x]) return;
          seen[x] = 1;
          past = past || x == T;
          if (x != T) f.blk[x].succs([&](int32_t s) { self(self, s); });
        };
        walk(walk, k.idom);
        if (!past) of[b] = rel;
        else {
          Guard g;
          g.any = ways;
          guards.push_back(g);
          of[b] = (int)guards.size() - 1;
          rel = 0;
        }
        c = cur[k.pred[0]];
        for (const Phi &p : k.phi) {
          int r = -1;
          for (Ref a : p.arg) r = std::max(r, redof(a));
          if (r >= 0) {
            for (size_t q = 0; q < p.blk.size(); q++)
              if (p.arg[q] != cur[p.blk[q]][r]) return false;
            c[r] = p.to;
            isred[p.to] = r;
            continue;
          }
          Ref v = p.arg.back();
          for (size_t q = p.arg.size() - 1; q-- > 0;) {
            Item t;
            t.i.op = Select;
            t.i.cls = p.cls;
            t.i.a = p.arg[q];
            t.i.b = v;
            t.i.to = v = q ? fresh(p.cls) : p.to;
            t.i.loc = k.loc;
            t.g = of[b];
            t.rel = rel;
            for (size_t w = 0; w < k.pred.size(); w++)
              if (k.pred[w] == p.blk[q]) t.sel = ways[w];
            items.push_back(t);
          }
        }
        for (size_t r = 0; r < red.size(); r++) {
          if (isred[c[r]] == (int)r && std::any_of(k.phi.begin(), k.phi.end(), [&](const Phi &p) { return p.to == c[r]; })) continue;
          for (int32_t p : k.pred)
            if (cur[p][r] != c[r]) return false;
        }
      }
      for (const Ins &i : k.ins) {
        if (i.op == Nop) continue;
        Item t;
        t.i = i;
        t.g = of[b];
        int ra = redof(i.a), rb = i.op == Ext || i.op == Load ? -1 : redof(i.b);
        if (i.op == Select && redof(i.aux) >= 0) return false;
        if (ra < 0 && rb < 0) {
          items.push_back(t);
          continue;
        }
        if (ra >= 0 && rb >= 0 && ra != rb) return false;
        int r = std::max(ra, rb);
        Redn &d = red[r];
        if (i.op == Cmp && ra != rb && uses[i.to] == 1 && i.acls == W && d.cls == W) {
          static const uint8_t Swap[16] = {0, 0, CcA, CcBE, CcE, CcNE, CcAE, CcB, 0, 0, 0, 0, CcG, CcLE, CcGE, CcL};
          if ((ra >= 0 ? i.a : i.b) != c[r]) return false;
          picks.push_back({i.to, ra >= 0 ? i.b : i.a, r, ra >= 0 ? i.cc : Swap[i.cc & 15]});   // (the reduction's value on the left)
          continue;
        }
        if (i.op == Select) {
          const Pick *p = nullptr;
          for (const Pick &q : picks)
            if (q.to == i.aux) p = &q;
          if (p) {
            // r cc x ? r : x
            Ref other = ra >= 0 ? i.b : i.a, mine = ra >= 0 ? i.a : i.b;
            if (p->k != r || ra == rb || other != p->x || mine != c[r]) return false;
            uint8_t cc = ra >= 0 ? p->cc : invert(p->cc), op;
            if (cc == CcG || cc == CcGE) op = RedMax;
            else if (cc == CcL || cc == CcLE) op = RedMin;
            else if (cc == CcA || cc == CcAE) op = RedUmax;
            else if (cc == CcB || cc == CcBE) op = RedUmin;
            else return false;
            if ((d.op != Nop && d.op != op) || t.g || i.cls != W) return false;
            d.op = op;
            t.i.a = other;
            t.i.b = 0;
          } else {
            // c ? r + x : r, where r + x is the last thing that was done with it: r + (c ? x : 0)
            size_t at = items.size();
            while (at-- > 0 && items[at].red != r) {}
            if (ra != rb || at >= items.size() || items[at].i.to != c[r] || uses[c[r]] != 1 || (i.a != c[r] && i.b != c[r]) || items[at].g != t.g) return false;
            Ref before = i.a == c[r] ? i.b : i.a;
            if (before != prior) return false;
            Item s, q = items[at];
            s.i = i;
            s.i.cls = d.cls;
            s.i.a = i.a == c[r] ? q.i.a : neutral(d);
            s.i.b = i.a == c[r] ? neutral(d) : q.i.a;
            s.i.to = fresh(d.cls);
            s.g = t.g;
            items.erase(items.begin() + (long)at);
            items.push_back(s);
            q.i.a = s.i.to;
            q.i.to = i.to;
            t = q;
          }
          prior = c[r];
          t.red = r;
          items.push_back(t);
          c[r] = i.to;
          isred[i.to] = r;
          continue;
        }
        uint8_t op = i.op == Sub ? (uint8_t)Add : i.op;
        if (ra == rb || (ra >= 0 ? i.a : i.b) != c[r] || i.cls != d.cls) return false;
        if (i.op == Sub && (rb >= 0 || isfp(i.cls))) return false;
        if (op != Add && op != And && op != Or && op != Xor) return false;
        if (isfp(i.cls) && (op != Add || !opt.assoc)) return false;
        if (d.op != Nop && d.op != op) return false;
        d.op = op;
        t.red = r;
        t.i.a = ra >= 0 ? i.b : i.a;
        t.i.b = 0;
        if (t.g) {   // (where it is not done, the neutral number is added)
          Item s;
          s.i.op = Select;
          s.i.cls = d.cls;
          s.i.a = t.i.a;
          s.i.b = neutral(d);
          s.i.to = fresh(d.cls);
          s.i.loc = i.loc;
          s.sel = t.g;
          items.push_back(s);
          t.i.a = s.i.to;
          t.g = 0;
        }
        prior = c[r];
        items.push_back(t);
        c[r] = i.to;
        isred[i.to] = r;
      }
      if (redof(k.jarg) >= 0) return false;
      for (const Pick &p : picks)
        if (p.to == k.jarg) return false;
    }
    for (size_t k = 0; k < red.size(); k++)
      if (red[k].latch != cur[T][k] || red[k].op == Nop) return false;
    return of[T] == 0;
  }
  Ref prior = 0;   // the reduction's value before the last item of one

  // AVX2: a load of 4 bytes at an address that does not go on by a constant, but is that of an array and a place which is
  // computed from what the loop reads (a table): a gather. The address is base + 4 * (l) x, with x of 1, 2 or 4 bytes. Not under a
  // condition: every lane would be read.
  bool gathers() {
    if (!opt.avx || opt.rvv) return false;
    std::vector<int> at(f.tmp.size(), -1);
    std::vector<char> varies(f.tmp.size(), 0);   // (no sum of the inductions)
    for (size_t k = 0; k < items.size(); k++) {
      const Ins &i = items[k].i;
      if (i.to <= 0) continue;
      at[(size_t)i.to] = (int)k;
      auto v = [&](Ref r) { return r > 0 && (size_t)r < varies.size() && varies[(size_t)r]; };
      varies[(size_t)i.to] = i.op == Load || i.op == And || i.op == Or || i.op == Xor || i.op == Shr || i.op == Sar || i.op == Select || i.op == Cmp ||
                             (i.op == Ext && i.size < 4) || v(i.a) || (i.op != Store && v(i.b));
    }
    auto item = [&](Ref r) -> const Ins * { return r > 0 && (size_t)r < at.size() && at[(size_t)r] >= 0 ? &items[(size_t)at[(size_t)r]].i : nullptr; };
    bool any = false;
    for (size_t k = 0; k < items.size(); k++) {
      const Item &t = items[k];
      if (t.i.op != Load || t.i.size != 4 || (t.i.cls != W && t.i.cls != S) || t.g || t.red >= 0) continue;
      const Ins *sum = item(t.i.a);
      if (!sum || sum->op != Add || sum->cls != L) continue;
      for (int side = 0; side < 2; side++) {
        const Ref base = side ? sum->b : sum->a, times = side ? sum->a : sum->b;
        if (!(base < 0 ? f.con[~base].sym >= 0 && !f.con[~base].thread && !f.con[~base].ext : base > 0 && !in[base])) continue;
        const Ins *m = item(times);
        if (!m || m->cls != L || !f.isnum(m->b) || !((m->op == Shl && f.num(m->b) == 2) || (m->op == Mul && f.num(m->b) == 4))) continue;
        if (m->a <= 0 || (size_t)m->a >= varies.size() || !varies[(size_t)m->a]) continue;
        const Ins *e = item(m->a);
        Ref x;
        bool sign = false;
        if (e && e->op == Ext && e->cls == L) {
          if (e->a <= 0 || f.tmp[e->a].cls != W) continue;
          x = e->a;
          sign = e->sign || e->size < 4;
          if (e->size < 4) {   // the number of 32 bits, with the places in w lanes
            Item w;
            w.i = *e;
            w.i.cls = W;
            w.i.to = x = fresh(W);
            w.g = t.g;
            items.insert(items.begin() + (long)k, w);
            for (int &p : at)
              if (p >= (int)k) p++;
            k++;
          }
        } else if (f.tmp[m->a].cls == W)
          x = m->a;   // (a w value in an operation of l: its high half is 0, as opt.cpp leaves it)
        else
          continue;
        Item &l = items[k];
        l.gather = base;
        l.gsign = sign;
        l.i.a = x;
        any = true;
        break;
      }
    }
    return any;
  }
  // A gather's reads are anywhere in their array. No store of the loop is to be in it: that C tests where it knows the array,
  // a variable of this file (an index out of it would be undefined).
  struct Table {
    int32_t sym;
    int64_t size;
  };
  std::vector<Table> tables;
  bool gatherable() {
    tables.clear();
    bool writes = false;
    for (const Acc &a : acc) writes = writes || a.store;
    for (const Item &t : items) {
      if (!t.gather) continue;
      if (vs != 32) return false;
      if (!t.gsign && range(t.i.a).lo < 0) return no("a place without a sign that may have 32 bits", t.i.loc);
      if (!writes) continue;
      const Con *c = t.gather < 0 ? &f.con[~t.gather] : nullptr;
      const auto known = c ? f.symsize.find(c->sym) : f.symsize.end();
      if (known == f.symsize.end()) return no("a read at a computed place from memory that the loop may write", t.i.loc);
      bool have = false;
      for (const Table &b : tables) have = have || b.sym == c->sym;
      if (!have) tables.push_back({c->sym, known->second});
    }
    if (tables.size() > 16) return no("more than 16 tables beside stores");
    return true;
  }

  // Operations whose result nothing reads are none of the loop.
  void drop() {
    std::vector<char> read(f.tmp.size(), 0);
    auto see = [&](Ref r) {
      if (r > 0) read[(size_t)r] = 1;
    };
    for (const Guard &g : guards) see(g.c);
    for (size_t k = items.size(); k-- > 0;) {
      Item &t = items[k];
      if (t.red < 0 && t.i.to > 0 && !read[(size_t)t.i.to] && (t.i.op <= Copy ? t.i.op != Store : t.i.op == Mulh || t.i.op >= Fsqrt)) {
        t.i.op = Nop;
        continue;
      }
      see(t.i.a), see(t.i.b);
      if (t.i.op == Select) see(t.i.aux);
    }
    items.erase(std::remove_if(items.begin(), items.end(), [](const Item &t) { return t.i.op == Nop; }), items.end());
  }

  // Two stores at one address, one on each side of a branch, become one of a choice.
  void join() {
    for (size_t y = 0; y < items.size(); y++) {
      Item &b = items[y];
      if (b.i.op != Store || !b.g || !guards[b.g].any.empty()) continue;
      const Guard gb = guards[b.g];
      for (size_t x = y; x-- > 0;) {
        Item &a = items[x];
        if (a.acc < 0 && a.i.op != Store && a.i.op != Load) continue;
        if (a.g == b.g && a.i.op == Load) continue;
        const Guard &ga = guards[a.g];
        if (a.i.op != Store || !a.g || !ga.any.empty() || ga.up != gb.up || ga.c != gb.c || ga.neg == gb.neg || a.i.b != b.i.b || a.i.size != b.i.size || a.i.cls != b.i.cls) break;
        Item s;
        s.i.op = Select;
        s.i.cls = b.i.size == 8 && !isfp(b.i.cls) ? (uint8_t)L : b.i.cls;
        s.i.a = a.i.a;
        s.i.b = b.i.a;
        s.i.to = fresh(s.i.cls);
        s.i.loc = b.i.loc;
        s.sel = a.g;
        s.g = s.rel = gb.up;
        b.i.a = s.i.to;
        b.g = gb.up;
        items.insert(items.begin() + (long)y, s);
        items.erase(items.begin() + (long)x);
        y = 0;   // (its new condition may have an opposite too)
        break;
      }
    }
  }

  bool strided(const Acc &a) const { return a.size > 1 && a.coef == 2 * a.size; }
  bool packed(const Acc &a) const { return a.size == 1 && a.coef >= 2 && a.coef <= 4; }
  // The groups of the packed accesses. Loads are made at the first of a group, so no store comes between its loads; stores at the
  // last, so none of the group's memory does, and all of the bytes of a step are written: what is between is not to be.
  bool group() {
    groups.clear();
    for (size_t x = 0; x < acc.size(); x++) {
      if (!packed(acc[x])) continue;
      if (vs != 32) return false;   // (why of the 32-byte attempt stays)
      if (vf < 8) return no("each second, third or fourth byte next to a type of 8 bytes");
      while (acc[x].group < 0) {
        const Acc a = acc[x];
        std::vector<int> may;
        for (size_t y = x; y < acc.size(); y++) {
          const Acc &b = acc[y];
          if (!a.store && b.store) break;
          if (packed(b) && b.group < 0 && b.root == a.root && b.coef == a.coef && b.store == a.store) may.push_back((int)y);
        }
        int low = (int)x;
        for (int y : may)
          if (acc[(size_t)y].off < acc[(size_t)low].off) low = y;
        Group g;
        g.low = low;
        for (int y : may)
          if (acc[(size_t)y].off - acc[(size_t)low].off < a.coef) g.of.push_back(y), acc[(size_t)y].group = (int)groups.size();
        if (a.store) {
          unsigned have = 0;
          for (int y : g.of) {
            const unsigned bit = 1u << (acc[(size_t)y].off - acc[(size_t)low].off);
            if (have & bit) return no("two stores to one byte");
            have |= bit;
          }
          if (have != (1u << a.coef) - 1) return no("a store to each second, third or fourth byte");
          for (int z = g.of.front() + 1; z < g.of.back(); z++)
            if (acc[(size_t)z].root == a.root && acc[(size_t)z].group != (int)groups.size()) return no("stores of each second, third or fourth byte with an access of the memory between them");
        }
        groups.push_back(std::move(g));
      }
    }
    return true;
  }
  bool samelane(const Acc &a, const Acc &b) const { return a.root == b.root && a.off == b.off && a.coef == b.coef && a.size == b.size; }
  struct Pair {            // two accesses that are compared in C: the second stands for all with its root, from LO bytes before it to HI behind it
    int first, second;
    int64_t lo = 0, hi = 0;
  };
  std::vector<Pair> pairs;

  // -Yz: with vectors of 64 bytes for the lanes of 8 bytes, twice as many of them, can the loop be built? The others are then Y. Only what
  // computes in 64 bits is of a Z: not a load backwards or of each second element, a store, a comparison, a choice or a sum of those, nor
  // doubles; a counter is not widened into them either.
  bool doubled() const {
    if (!opt.zmm || nb != 4 || !red.empty()) return false;
    for (const Item &t : items) {
      const Ins &i = t.i;
      if (i.to > 0 && info[i.to].k == Lin) continue;
      if (i.cls == D || ((i.op == Cmp || i.op == Cast || i.op == Exts || i.op == Truncd || i.op == Sitof || i.op == Ftosi) && (i.acls == D || i.acls == L))) return false;
      if (i.op == Store) {
        if (i.size == 8) return false;
        continue;
      }
      if (i.cls != L) continue;
      if (i.op == Load) {
        const Acc &a = acc[(size_t)(t.acc < 0 ? 0 : t.acc)];
        if (t.acc < 0 || i.size == 8 || a.coef < 0 || strided(a) || a.g > 0) return false;
        continue;
      }
      if (i.op != Add && i.op != Sub && i.op != Mul && i.op != And && i.op != Or && i.op != Xor && i.op != Neg && i.op != Shl && i.op != Shr && i.op != Sar && i.op != Ext && i.op != Select) return false;
      for (Ref r : {i.a, i.b})
        if (r > 0 && info[r].k == Lin) return false;
    }
    return true;
  }
  // -Yw: can a loop of integers whose largest values have 1, 2 or 4 bytes be built with vectors of 64 bytes? Not one with floats or values
  // of 8 bytes, a sum or the like, a gather, a mask load or store, elements that are not next to each other in order, or a counter that is a
  // lane's operand. (Floats measured no faster in 64 bytes, and one filter slower.)
  // 64-byte vectors of doubles: unit-stride loads and stores of 8 bytes only, no reductions or
  // conditional accesses (those stay at 32 bytes, where doubled() and the masked paths handle them).
  bool zmm_doubles() const {
    if (!opt.zmm || !red.empty()) return false;
    for (const Item &t : items) {
      const Ins &i = t.i;
      if (t.skip || (i.to > 0 && info[i.to].k == Lin)) continue;
      if (t.gather) return false;
      if (t.acc >= 0) {
        const Acc &a = acc[(size_t)t.acc];
        // doubles only: an int64 loop (most == 8 too) keeps 32 bytes, as before
        if (a.size != 8 || a.coef != 8 || a.g > 0 || i.cls != D) return false;
      }
      if (i.to > 0 && info[i.to].k == Lane && i.cls == L) return false;   // 64-bit integer arithmetic
    }
    return true;
  }
  bool straight() const {
    if (!opt.zmmbw || !red.empty()) return false;
    for (const Item &t : items) {
      const Ins &i = t.i;
      if (t.skip || (i.to > 0 && info[i.to].k == Lin)) continue;
      if (t.gather) return false;
      if (t.acc >= 0) {
        const Acc &a = acc[(size_t)t.acc];
        if (a.coef != a.size || a.size > 4) return false;
        if (a.g > 0) {   // (only a load that is there whatever the condition is: a load like others, as below)
          if (a.store) return false;
          bool known = false;
          for (const Acc &b : acc) known = known || (b.g <= 0 && samelane(a, b));
          if (!known) return false;
        }
      }
      if (i.op == Load) {
        if (i.cls != W) return false;
        continue;
      }
      if (i.op == Store) {
        if (i.size > 4 || isfp(i.cls)) return false;
      } else {
        if (i.cls != W || (i.op == Cmp && i.acls != W)) return false;
        if (i.op != Add && i.op != Sub && i.op != Mul && i.op != And && i.op != Or && i.op != Xor && i.op != Neg && i.op != Shl && i.op != Shr && i.op != Sar && i.op != Ext && i.op != Select && i.op != Cmp) return false;
      }
      for (Ref r : {i.a, i.op == Store ? 0 : i.b, i.op == Select && t.sel < 0 ? (Ref)i.aux : 0})
        if (r > 0 && ((info[r].k == Lin && info[r].coef) || isfp(f.tmp[r].cls))) return false;
    }
    return true;
  }
  // Can it be done with vectors of SIZE bytes?
  bool plan(int size) {
    vs = std::min(size, 32);
    zmm = size == 64;
    pairs.clear();
    int most = nb;
    bool forward = false, fp = false;
    auto see = [&](uint8_t c) { most = std::max(most, width(c)), fp = fp || isfp(c); };
    for (const Item &t : items) {
      if (t.i.to > 0 && info[t.i.to].k == Lin) continue;
      if (t.i.op == Cmp) info[t.i.to].mw = (uint8_t)width(t.i.acls);
      if (t.skip) continue;
      if (t.high >= 0) see(W);
      else if (t.i.op != Store) see(t.i.cls);
      else if (!isfp(t.i.cls) && t.i.size < 8) see(W);
      else see(t.i.size == 8 ? (uint8_t)L : (uint8_t)W);
      if (t.i.op == Cmp || t.i.op == Cast || t.i.op == Sitof || t.i.op == Ftosi || t.i.op == Exts || t.i.op == Truncd) see(t.i.acls);
    }
    vf = vs / most;
    if (size == 64) {
      if (most == 8 && doubled()) vf *= 2;
      else if (most == 8 && zmm_doubles()) vs = 64, vf = 8;
      else if (most <= 4 && straight()) vs = 64, vf = 64 / most;
      else return false;
    }
    const bool avx = vs >= 32 || opt.rvv;
    if (most > 8) return no("a type without vectors");
    if (f.isnum(from) && f.isnum(bound) && (step > 0 ? f.num(bound) - f.num(from) : f.num(from) - f.num(bound)) / (step > 0 ? step : -step) < vf) return no("fewer iterations than a vector has lanes");
    for (Acc &a : acc) {
      a.with = -1, a.first = false, a.group = -1;
      if (a.coef > 0) forward = true;
      if (a.size * vf < 4) return no("elements too small next to the largest type of the loop");
    }
    dir = forward ? 1 : -1;
    for (const Acc &a : acc)
      if (nb < 4 && a.coef * dir < 0 && (vs < 32 || opt.rvv)) return false;   // (turn: vpshufb, in blocks with VEX instructions)
    if (nb < 4)
      for (const Acc &a : acc)
        if (strided(a)) return false;
    for (const Item &t : items)
      if (t.i.op == Cmp && t.i.acls == L && !avx) return no("a comparison of 64-bit integers (needs -mavx2)", t.i.loc);
    // two accesses of the elements in turn
    for (size_t x = 0; x < acc.size() && !opt.rvv; x++)
      for (size_t y = x + 1; y < acc.size() && strided(acc[x]) && acc[x].with < 0; y++) {
        Acc &a = acc[x], &b = acc[y];
        if (a.root == b.root && b.coef == a.coef && b.size == a.size && b.store == a.store && !a.g && !b.g && b.with < 0 && (b.off - a.off == a.size || a.off - b.off == a.size)) {
          bool ok = true;   // (the first is made where the second is, or a load the other way round)
          for (size_t z = x + 1; z < y; z++) ok = ok && (a.store ? acc[z].root != a.root : !acc[z].store);
          if (ok) a.with = (int)y, b.with = (int)x, a.first = true;
        }
        if (a.store && b.store && a.root == b.root) break;
      }
    for (Acc &a : acc) {
      if (a.store && strided(a) && a.with < 0 && !opt.rvv) return no("a store to each second element");   // (what is between is not to be written)
      if (!a.g) continue;
      bool known = false;   // is it there, whatever the condition is?
      for (const Acc &b : acc) known = known || (!b.g && samelane(a, b));
      if (known && !a.store) a.g = -1;   // (a load like others)
      else if (!avx || (a.size != 4 && a.size != 8) || strided(a)) return no(a.store ? "a store under a condition (4 and 8 bytes: with -mavx2)" : "a load under a condition (4 and 8 bytes: with -mavx2)");
    }
    if (opt.neon) {
      // Advanced SIMD has no load or store of each second element or under a mask, and no product of 64-bit lanes
      for (const Acc &a : acc) {
        if (strided(a)) return no("an address that goes on by more than an element");
        if (a.g > 0) return no(a.store ? "a store under a condition" : "a load under a condition");
      }
      for (const Item &t : items)
        if (t.i.op == Mul && t.i.cls == L && t.i.to > 0 && info[t.i.to].k == Lane) return no("a product of 64-bit integers", t.i.loc);
    }
    if (!gatherable()) return false;
    if (!group()) return false;
    // X comes before Y in the body. X of a later iteration came behind Y of an earlier one, and is before it now
    for (size_t x = 0; x < acc.size(); x++)
      for (size_t y = x + 1; y < acc.size(); y++) {
        const Acc &a = acc[x], &b = acc[y];
        if (!a.store && !b.store) continue;
        if (a.root != b.root) {
          if (apart(a, b)) continue;
          const int st = (int)(a.store ? x : y), to = (int)(a.store ? y : x);   // (a store, and what it could write over)
          bool have = false;
          for (Pair &p : pairs) {
            const Acc &c = acc[(size_t)p.first], &d = acc[(size_t)p.second], &u = acc[(size_t)st], &v = acc[(size_t)to];
            if (c.at == v.at && d.at == u.at && c.size == v.size && d.size == u.size && !p.lo && !p.hi) have = true;
            if (have || c.at != u.at || c.size != u.size || d.root != v.root || d.coef != v.coef || d.size != v.size) continue;
            if (std::max(p.hi, v.off - d.off) - std::min(p.lo, v.off - d.off) > 256) continue;   // (what is far apart may be apart from the store as well)
            p.lo = std::min(p.lo, v.off - d.off), p.hi = std::max(p.hi, v.off - d.off);
            have = true;
          }
          if (!have) pairs.push_back({st, to});
          continue;
        }
        if (a.coef != b.coef) return no("two steps through the same memory");
        for (int64_t k = 1; k < vf; k++) {
          int64_t d = a.off + k * a.coef - b.off;
          if (d < b.size && d > -(int64_t)a.size) return no("an iteration that reads what one before it wrote");
        }
      }
    return pairs.size() <= 160 || no("more than 160 pairs of arrays that could overlap");   // (chromanr: a window of 11 x 11 of two planes)
  }

  // ---- what is built

  int32_t at = 0;          // the block that gets the instructions
  Ref put(Ins i, uint8_t cls) {
    i.cls = cls;
    i.to = f.newtmp(cls);
    i.loc = loc;
    f.blk[at].ins.push_back(i);
    return i.to;
  }
  int32_t loc = 0;
  Ref op(uint8_t o, uint8_t cls, Ref a, Ref b = 0) {
    Ins i;
    i.op = o;
    i.acls = cls;
    i.a = a;
    i.b = b;
    return put(i, cls);
  }
  Ref test(uint8_t cc, uint8_t acls, Ref a, Ref b) {
    Ins i;
    i.op = Cmp;
    i.cc = cc;
    i.acls = acls;
    i.a = a;
    i.b = b;
    return put(i, W);
  }
  Ref ext(Ref a, uint8_t cls, bool sign) {
    Ins i;
    i.op = Ext;
    i.size = 4;
    i.sign = sign;
    i.a = a;
    return put(i, cls);
  }
  uint8_t holds(int w) const { return w * vf > 32 ? Z : w * vf > 16 ? Y : X; }   // the class of a vector whose lanes have W bytes
  Ref vecx(uint8_t c, uint8_t o, uint8_t e, Ref a, Ref b = 0, int32_t aux = 0) {
    Ins i;
    i.op = Vec;
    i.cc = o;
    i.acls = e == W && nb < 4 ? nb == 1 ? LaneB : LaneH : e;
    i.a = a;
    i.b = b;
    i.aux = aux;
    if (opt.rvv) i.size = (uint8_t)std::min(vf, 16 / (i.acls == LaneB ? 1 : i.acls == LaneH ? 2 : i.acls == W || i.acls == S ? 4 : 8));
    return put(i, o == VLow ? e : c);
  }
  Ref vec(uint8_t o, uint8_t e, Ref a, Ref b = 0, int32_t aux = 0) { return vecx(holds(width(e)), o, e, a, b, aux); }
  Ref vconst(uint8_t c, uint64_t lo, uint64_t hi) { return vecx(c, VConst, L, f.number((int64_t)lo), f.number((int64_t)hi)); }
  uint64_t all(int64_t v, int w) const {   // the number V in each lane of 8 bytes
    if (w == 1) return (uint8_t)v * 0x0101010101010101ull;
    if (w == 2) return (uint16_t)v * 0x0001000100010001ull;
    return w == 4 ? (uint64_t)(uint32_t)v | (uint64_t)v << 32 : (uint64_t)v;
  }
  int32_t newblk() {
    f.blk.emplace_back();
    f.blk.back().loc = loc;
    return (int32_t)f.blk.size() - 1;
  }

  typedef std::vector<Ref> Map;
  // The scalar R in the block AT, where M has the inductions.
  Ref clone(Ref r, Map &m) {
    if (r <= 0 || !in[r]) return r;
    if (m[r]) return m[r];
    Ins i = *def(r);
    if (i.op == Ext && i.cls == L && i.size == 4 && counts(i.a, i.sign)) return m[r] = clone(i.a, m);   // (which is an l here)
    i.a = clone(i.a, m);
    if (i.b) i.b = clone(i.b, m);
    return m[r] = put(i, i.cls);
  }

  int32_t Q = 0, V = 0;
  Map mv;                                          // the scalars of V
  std::vector<Ref> lane;                           // the vectors
  std::vector<std::pair<std::pair<Ref, int>, Ref>> same;   // the vectors of what does not change
  template <class F> Ref early(F fn) {             // made in Q
    int32_t was = at;
    at = Q;
    Ref v = fn();
    at = was;
    return v;
  }
  Ref steady(Ref r, uint8_t e) {                   // R in all lanes
    for (auto &p : same)
      if (p.first.first == r && p.first.second == e) return p.second;
    Ref v = early([&] {
      const int w = width(e);
      if (f.isnum(r)) return vconst(holds(w), all(f.num(r), w), all(f.num(r), w));
      if (w >= 4) return vec(VBcast, e, r);
      Ref x = op(Mul, W, op(And, W, r, f.number(w == 1 ? 0xff : 0xffff)), f.number(w == 1 ? 0x01010101 : 0x00010001));
      return vecx(holds(w), VBcast, L, op(Mul, L, ext(x, L, false), f.number(0x100000001ll)));
    });
    same.push_back({{r, e}, v});
    return v;
  }
  Ref fixed(int w, uint64_t v) {                   // V in all lanes of W bytes
    return early([&] { return vconst(holds(w), all((int64_t)v, w), all((int64_t)v, w)); });
  }
  Ref ramp(uint8_t e, uint64_t c) {                // 0, c, 2 * c ..., or the other way round
    return early([&] {
      auto num = [&](uint64_t k) { return dir > 0 ? k * c : ((uint64_t)vf - 1 - k) * c; };
      auto half = [&](uint64_t k) { return e == L ? vconst(X, num(k), num(k + 1)) : vconst(X, (uint32_t)num(k) | num(k + 1) << 32, (uint32_t)num(k + 2) | num(k + 3) << 32); };
      Ref r = half(0);
      return holds(width(e)) == Y ? vecx(Y, VPair, L, r, half(e == L ? 2 : 4)) : r;
    });
  }
  // The lanes of V, of FROM bytes, with TO (4 or 8) bytes.
  Ref widen(Ref v, int from, int to, bool sign) {
    if (from == to) return v;
    if (to == 8 && from < 4) v = widen(v, from, 4, sign), from = 4;
    if (vs >= 32 || opt.rvv) return vecx(holds(to), VMovx, to == 8 ? L : W, v, 0, from | (sign ? 16 : 0));
    if (to == 2) return sign ? vecx(X, VSar, W, vecx(X, VUnpk, W, v, v, 1), 0, 8) : vecx(X, VUnpk, W, v, fixed(2, 0), 1);
    if (from == 4) return vecx(X, VUnpk, W, v, sign ? vecx(X, VSar, W, v, 0, 31) : fixed(4, 0), 4);
    Ref o = sign ? 0 : fixed(4, 0);
    if (from == 1) v = vecx(X, VUnpk, W, v, sign ? v : o, 1);
    v = vecx(X, VUnpk, W, v, sign ? v : o, 2);
    return sign ? vecx(X, VSar, W, v, 0, 32 - 8 * from) : v;
  }
  Ref narrow(Ref v, int from, int to, bool clean = false) {   // (their low bytes; clean: the others are 0)
    if (from == to) return v;
    if (opt.rvv) {
      for (; from > to; from /= 2) v = vecx(X, VNarrow, from == 8 ? (uint8_t)W : from == 4 ? LaneH : LaneB, v);
      return v;
    }
    if (holds(from) == Z) {   // (vpmovqd, vpmovdw, vpmovdb, vpmovwb: the low bytes, in order)
      if (from == 8) return narrow(vecx(Y, VNarrow, W, v, 0, 8 * 16 + 4), 4, to, clean);
      return vecx(holds(to), VNarrow, W, v, 0, from * 16 + to);
    }
    const bool y = holds(from) == Y;
    auto halves = [&](uint8_t o, int32_t aux, Ref v) {
      Ref a = y ? vecx(X, VHalf, L, v) : v, b = y ? vecx(X, VHalf, L, v, 0, 1) : v;
      return vecx(X, o, S, a, b, aux);
    };
    if (from == 8) {
      v = y ? halves(VShuf2, 0x88, v) : vecx(X, VShuf, W, v, 0, 0x88);
      return to == 4 ? v : narrow(v, 4, to, clean);
    }
    if (from == 2) return halves(VPack, 2, clean ? v : vecx(holds(2), VAnd, W, v, fixed(2, 0xff)));
    if (to == 2 && vs == 16) {   // (SSE2 packs with a sign)
      v = vecx(X, VSar, W, vecx(X, VShl, W, v, 0, 16), 0, 16);
      return vecx(X, VPack, W, v, v, 0);
    }
    if (!clean) v = vecx(holds(4), VAnd, W, v, fixed(4, to == 1 ? 0xff : 0xffff));
    v = halves(VPack, vs >= 32 ? 1 : 0, v);
    return to == 1 ? vecx(X, VPack, W, v, v, 2) : v;
  }
  Ref shuffle(Ref v, const uint8_t *m) {   // the bytes of an X at the places M (0x80: 0)
    uint64_t q[2];
    for (int h = 0; h < 2; h++) {
      q[h] = 0;
      for (int k = 7; k >= 0; k--) q[h] = q[h] << 8 | m[8 * h + k];
    }
    return vecx(X, VShufb, W, v, vconst(X, q[0], q[1]));
  }
  Ref turn(Ref v, int w) {   // the lanes the other way round
    if (opt.rvv) return vecx(X, VTurn, w == 1 ? LaneB : w == 2 ? LaneH : w == 4 ? (uint8_t)W : (uint8_t)L, v);
    if (w < 4) {   // (bytes and halves: by pshufb; of 32 bytes, in each half, which are then exchanged)
      const int n = holds(w) == Y ? 16 : vf * w;
      uint8_t m[16];
      for (int i = 0; i < 16; i++) m[i] = i < n ? (uint8_t)(n - w - (i / w) * w + i % w) : 0x80;
      if (holds(w) == X) return shuffle(v, m);
      uint64_t q[2] = {0, 0};
      for (int k = 15; k >= 0; k--) q[k / 8] = q[k / 8] << 8 | m[k];
      const Ref half = vconst(X, q[0], q[1]);
      v = vecx(Y, VShufb, W, v, vecx(Y, VPair, L, half, half));
      return vecx(Y, VPermq, L, v, 0, 0x4e);
    }
    if (holds(w) == X) return vf * w == 8 ? vecx(X, VShuf, W, v, 0, 0xe1) : vecx(X, VShuf, W, v, 0, w == 4 ? 0x1b : 0x4e);
    if (w == 4) v = vecx(Y, VShuf, W, v, 0, 0x1b);
    return vecx(Y, VPermq, L, v, 0, w == 4 ? 0x4e : 0x1b);
  }
  // The low 64 bits of the products of two vectors of l; HA, HB: half() of the factors. The instruction takes the low halves.
  Ref product64(Ref a, Ref b, int ha, int hb) {
    auto mul = [&](Ref a, Ref b, int sign) { return vecx(holds(8), VMul, W, a, b, sign); };
    if (ha & hb & 2) return mul(a, b, 0);
    if (ha & hb & 1) return mul(a, b, 1);
    if (opt.avx512) return vec(VMul, L, a, b);
    // lo(a) lo(b) + ((hi(a) lo(b) + lo(a) hi(b)) << 32); a high half that is 0 has no term
    Ref low = mul(a, b, 0), high = 0;
    auto term = [&](Ref t) { high = high ? vec(VAdd, L, high, t) : t; };
    if (!(ha & 2)) term(mul(vec(VShr, L, a, 0, 32), b, 0));
    if (!(hb & 2)) term(mul(a, vec(VShr, L, b, 0, 32), 0));
    return high ? vec(VAdd, L, low, vec(VShl, L, high, 0, 32)) : low;
  }
  Ref value(Ref r, uint8_t e) {
    if (r > 0 && info[r].k == Mask) {
      Ref v = narrow(lane[r], info[r].mw, nb);
      if (!info[r].flip) return nb == 1 ? vec(VAnd, W, v, fixed(1, 1)) : vec(VShr, W, v, 0, 8 * nb - 1);
      return vec(VAdd, W, v, steady(f.number(1), W));
    }
    if (r > 0 && info[r].k == Lane) {
      if (e == W && f.tmp[r].cls == L && nb == 4) return narrow(lane[r], 8, 4);
      // A w value where an l one is read (a store of 8 bytes, an operand of an l sum): the optimizer took an extension without a sign
      // away there, since the instruction that makes a w value clears the register's high half. A lane has no such half.
      if (e == L && f.tmp[r].cls == W && nb == 4) return widen(lane[r], 4, 8, false);
      return lane[r];
    }
    if (r > 0 && info[r].k == Lin) {
      if (int64_t c = info[r].coef) return vec(VAdd, e, vec(VBcast, e, clone(r, mv)), ramp(e, (uint64_t)c));
      return vec(VBcast, e, clone(r, mv));
    }
    return steady(r, e);
  }

  // ---- masks

  struct M {
    Ref v = 0;             // 0: all lanes
    bool inv = false;
  };
  Ref resize(Ref v, int from, int to) { return from < to ? widen(v, from, to, true) : narrow(v, from, to); }
  M cond(Ref c, int w) {
    if (c > 0 && info[c].k == Mask) return {resize(lane[c], info[c].mw, w), info[c].flip};
    return {resize(vec(VEq, W, value(c, W), steady(f.number(0), W)), nb, w), true};
  }
  Ref logic(uint8_t o, int w, Ref a, Ref b) { return vecx(holds(w), o, opt.rvv && w == 8 ? L : W, a, b); }
  M both(M a, M b, int w) {
    if (!a.v || !b.v) return a.v ? a : b;
    if (a.inv && b.inv) return {logic(VOr, w, a.v, b.v), true};
    if (a.inv != b.inv) return {a.inv ? logic(VAndn, w, a.v, b.v) : logic(VAndn, w, b.v, a.v), false};
    return {logic(VAnd, w, a.v, b.v), false};
  }
  // The mask of the condition G, with lanes of W bytes, where REL is known to be true.
  M mask(int g, int rel, int w) {
    if (g == rel || !g) return {};
    const Guard k = guards[(size_t)g];
    if (k.any.empty()) {
      M c = cond(k.c, w);
      c.inv = c.inv != k.neg;
      return both(c, mask(k.up, rel, w), w);
    }
    M r = mask(k.any[0], rel, w);
    for (size_t i = 1; i < k.any.size() && r.v; i++) {   // a or b = not (not a and not b)
      M m = mask(k.any[i], rel, w);
      if (!m.v) return m;
      r.inv = !r.inv, m.inv = !m.inv;
      r = both(r, m, w);
      r.inv = !r.inv;
    }
    return r;
  }
  Ref choose(M m, int w, Ref a, Ref b, bool za, bool zb) {   // za, zb: they are 0
    if (!m.v) return a;
    if (m.inv) std::swap(a, b), std::swap(za, zb);
    if (zb) return logic(VAnd, w, a, m.v);
    if (za) return logic(VAndn, w, m.v, b);
    return logic(VOr, w, logic(VAnd, w, a, m.v), logic(VAndn, w, m.v, b));
  }
  bool zero(Ref r) { return f.isnum(r) && !f.num(r); }

  // ---- memory

  struct Walk {            // an address that steps in the vector loop by itself
    Ref root, x0, x, x2;
    int64_t coef;
  };
  std::vector<Walk> walks;
  Map mc;                  // the scalars of C
  int32_t C = 0;
  // Is R cheaper as a sum of its own than made from the inductions each time?
  bool dear(Ref r, int depth = 0) {
    if (r <= 0 || !in[r]) return false;
    const Ins *i = def(r);
    if (!i) return false;
    if (i->op == Ext) return !counts(i->a, i->sign);
    return depth > 5 || i->cls != L || dear(i->a, depth + 1) || dear(i->b, depth + 1);
  }
  Ref address(const Acc &a, int64_t more) {   // of its lowest element, and MORE
    if (a.coef < 0) more += a.coef * (vf - 1);
    Ref r = 0;
    if (dear(a.root)) {
      for (const Walk &w : walks)
        if (w.root == a.root) r = w.x;
      if (!r) {
        int32_t was = at;
        at = C;
        Ref x0 = clone(a.root, mc);
        at = was;
        walks.push_back({a.root, x0, r = f.newtmp(L), 0, a.coef});
      }
      more += a.off - a.zero;
    } else
      r = clone(a.at, mv);
    return more ? op(Add, L, r, f.number(more)) : r;
  }
  Ref load(const Acc &a, int64_t more, int bytes) {
    Ins l;
    l.op = Load;
    if (opt.rvv) l.aux = a.size;
    l.size = (uint8_t)bytes;
    l.a = address(a, more);
    return put(l, bytes == 64 ? Z : bytes == 32 ? Y : X);
  }
  void store(const Acc &a, int64_t more, int bytes, Ref v) {
    Ins s;
    s.op = Store;
    s.cls = bytes == 64 ? Z : bytes == 32 ? Y : X;
    s.size = (uint8_t)bytes;
    if (opt.rvv) s.aux = a.size;
    s.a = v;
    s.b = address(a, more);
    s.loc = loc;
    f.blk[at].ins.push_back(s);
  }
  struct Two {             // the vectors of two accesses in turn
    int acc;
    Ref lo, hi;
  };
  std::vector<Two> twos;
  std::vector<Ref> wait;   // of a store that is made with a later one: its value
  // The bytes of a group of loads: for each distance from its lowest access, vf of them, coef apart. With 32 lanes, 16 at a time.
  // What is read lies between the first and the last byte that the steps of this turn read.
  void deinterleave(Group &g) {
    const Acc &low = acc[(size_t)g.low];
    const int s = (int)low.coef, lanes = vf > 16 ? 16 : vf;
    int span = 0;
    for (int y : g.of) span = std::max(span, (int)(acc[(size_t)y].off - low.off));
    const int len = s * (lanes - 1) + span + 1, c = len >= 16 ? 16 : 8, chunks = (len + c - 1) / c;
    g.got.assign((size_t)span + 1, 0);
    std::vector<Ref> half((size_t)span + 1, 0);
    for (int h = 0; h < vf / lanes; h++) {
      std::vector<Ref> in((size_t)chunks);
      for (int k = 0; k < chunks; k++) in[(size_t)k] = load(low, s * lanes * h + std::min(c * k, len - c), c);
      for (int d = 0; d <= span; d++) {
        bool wanted = false;
        for (int y : g.of) wanted = wanted || acc[(size_t)y].off - low.off == d;
        if (!wanted) continue;
        Ref v = 0;
        for (int k = 0; k < chunks; k++) {
          const int from = std::min(c * k, len - c), before = k ? std::min(c * (k - 1), len - c) + c : 0;
          uint8_t m[16];
          bool any = false;
          for (int i = 0; i < 16; i++) {
            const int at = s * i + d;
            const bool here = i < lanes && at >= before && at >= from && at < from + c;
            m[i] = here ? (uint8_t)(at - from) : 0x80;
            any = any || here;
          }
          if (!any) continue;
          Ref part = shuffle(in[(size_t)k], m);
          v = v ? vecx(X, VOr, W, v, part) : part;
        }
        if (!h) half[(size_t)d] = v;
        if (vf > 16 && h) v = vecx(Y, VPair, L, half[(size_t)d], v);
        g.got[(size_t)d] = v;
      }
    }
  }
  // The stores of a group: V has the bytes of each distance from the lowest, which go into the memory in turn
  void interleave(const Group &g, const std::vector<Ref> &v) {
    const Acc &low = acc[(size_t)g.low];
    const int s = (int)low.coef, lanes = vf > 16 ? 16 : vf;
    for (int h = 0; h < vf / lanes; h++) {
      std::vector<Ref> x = v;
      if (vf > 16)
        for (Ref &r : x) r = vecx(X, VHalf, L, r, 0, h);
      for (int from = 0; from < s * lanes; from += 16) {
        const int c = std::min(16, s * lanes - from);
        Ref o = 0;
        for (int d = 0; d < s; d++) {
          uint8_t m[16];
          for (int i = 0; i < 16; i++) m[i] = i < c && (from + i) % s == d ? (uint8_t)((from + i) / s) : 0x80;
          Ref part = shuffle(x[(size_t)d], m);
          o = o ? vecx(X, VOr, W, o, part) : part;
        }
        store(low, s * lanes * h + from, c, o);
      }
    }
  }
  Ref load(const Item &t) {
    if (t.gather) {
      const Ref x = value(t.i.a, W);
      return vecx(holds(4), VGather, W, x, t.gather);
    }
    const Acc &a = acc[(size_t)t.acc];
    const int w = width(t.i.cls), z = a.size;
    if (packed(a)) {
      Group &g = groups[(size_t)a.group];
      if (t.acc == g.of.front()) deinterleave(g);
      return widen(g.got[(size_t)(a.off - acc[(size_t)g.low].off)], 1, w, t.i.sign);
    }
    if (strided(a) && opt.rvv) {
      Ins l;
      l.op = Maskload;
      l.size = (uint8_t)z;
      l.acls = (uint8_t)vf;
      l.a = address(a, 0);
      return widen(put(l, X), z, w, t.i.sign);
    }
    if (strided(a)) {
      const bool y = holds(w) == Y;
      const int n = vf * w;
      auto pick = [&](Ref lo, Ref hi, int sel) {   // sel: 0, 1: the even or odd ones; 2: the even ones of lo and the odd ones of hi
        static const uint8_t Four[3] = {0x88, 0xdd, 0xd8}, Eight[3] = {0x44, 0xee, 0xe4};
        Ref v = vecx(holds(w), VShuf2, S, lo, hi, (w == 4 ? Four : Eight)[sel]);
        return y ? vecx(Y, VPermq, L, v, 0, 0xd8) : v;
      };
      if (n == 8) {   // (two lanes of 4 bytes: 1 with 3 in between)
        if (a.with < 0) return vecx(X, VUnpk, W, load(a, 0, 4), load(a, 2 * w, 4), 4);
        const Acc &o = acc[(size_t)a.with];
        const Acc &low = a.off < o.off ? a : o;
        Ref v = load(low, 0, 16);
        return vecx(X, VShuf, W, v, 0, a.off < o.off ? 0x88 : 0xdd);
      }
      // (one alone: the second vector ends with the last element)
      if (a.with < 0) return pick(load(a, 0, n), load(a, n - w, n), 2);
      const Acc &o = acc[(size_t)a.with];
      const int id = std::min(t.acc, a.with);
      const Two *p = nullptr;
      for (const Two &q : twos)
        if (q.acc == id) p = &q;
      if (!p) {
        const Acc &low = a.off < o.off ? a : o;
        twos.push_back({id, load(low, 0, n), load(low, n, n)});
        p = &twos.back();
      }
      return pick(p->lo, p->hi, a.off < o.off ? 0 : 1);
    }
    Ref v;
    const bool back = a.coef * dir < 0;
    if (a.g > 0) {
      Ins l;
      l.op = Maskload;
      l.size = (uint8_t)z;
      if (opt.rvv) l.acls = (uint8_t)vf;
      l.b = real(mask(a.g, 0, z), z);
      if (back) l.b = turn(l.b, z);
      l.a = address(a, 0);
      v = put(l, holds(z));
    } else
      v = load(a, 0, z * vf);
    v = widen(v, z, w, t.i.sign);
    return back ? turn(v, w) : v;
  }
  Ref real(M m, int w) { return m.inv ? logic(VXor, w, m.v, fixed(w, ~0ull)) : m.v; }
  void store(const Item &t) {
    const Acc &a = acc[(size_t)t.acc];
    const uint8_t e = t.i.size == 8 && !isfp(t.i.cls) ? (uint8_t)L : t.i.cls;
    const int w = width(e), z = a.size, n = vf * w;
    Ref v = value(t.i.a, e);
    if (strided(a) && opt.rvv) {
      Ins s;
      s.op = Maskstore;
      s.cls = X;
      s.acls = (uint8_t)vf;
      s.size = (uint8_t)z;
      s.a = narrow(v, w, z);
      s.b = address(a, 0);
      s.loc = loc;
      f.blk[at].ins.push_back(s);
      return;
    }
    if (packed(a)) {
      const Group &g = groups[(size_t)a.group];
      wait[(size_t)t.acc] = narrow(v, w, 1, t.i.cls == W && within(range(t.i.a), 1, false));
      if (t.acc != g.of.back()) return;
      std::vector<Ref> of((size_t)a.coef);
      for (int y : g.of) of[(size_t)(acc[(size_t)y].off - acc[(size_t)g.low].off)] = wait[(size_t)y];
      return interleave(g, of);
    }
    if (strided(a)) {
      if (a.first) {
        wait[(size_t)t.acc] = v;
        return;
      }
      const Acc &o = acc[(size_t)a.with];
      Ref u = wait[(size_t)a.with];
      const Acc &low = a.off < o.off ? a : o;
      if (a.off < o.off) std::swap(u, v);
      const uint8_t c = holds(w);
      Ref lo = vecx(c, VUnpk, W, u, v, w), hi = n == 8 ? 0 : vecx(c, VUnpk, W, u, v, w | 16);
      if (c == Y) {
        Ref x = vecx(Y, VPerm2, L, lo, hi, 0x20);
        hi = vecx(Y, VPerm2, L, lo, hi, 0x31);
        lo = x;
      }
      store(low, 0, n == 8 ? 16 : n, lo);
      if (hi) store(low, n, n, hi);
      return;
    }
    const bool back = a.coef * dir < 0;
    if (back) v = turn(v, w);
    v = narrow(v, w, z, t.i.cls == W && z < 4 && within(range(t.i.a), z, false));
    if (a.g > 0) {
      Ins s;
      s.op = Maskstore;
      s.cls = holds(z);
      s.size = (uint8_t)z;
      if (opt.rvv) s.acls = (uint8_t)vf;
      s.a = v;
      Ref m = real(mask(a.g, 0, z), z);
      s.aux = back ? turn(m, z) : m;
      s.b = address(a, 0);
      s.loc = loc;
      f.blk[at].ins.push_back(s);
      return;
    }
    store(a, 0, z * vf, v);
  }

  Ref extreme(uint8_t o, Ref a, Ref b, uint8_t c) {   // the larger or smaller lanes, of class C
    if (opt.rvv) return vecx(c, VMinmax, W, a, b, o - RedMax);
    Ref x = a, y = b;
    if (o >= RedUmax) {
      Ref top = fixed(4, 0x80000000u);
      if (holds(4) == Y && c == X) top = vecx(X, VHalf, L, top);
      x = vecx(c, VXor, W, a, top), y = vecx(c, VXor, W, b, top);
    }
    Ref m = vecx(c, VGt, W, x, y);
    if (o == RedMin || o == RedUmin) std::swap(a, b);
    return vecx(c, VOr, W, vecx(c, VAnd, W, a, m), vecx(c, VAndn, W, m, b));
  }
  static uint8_t vop(uint8_t o) { return o == Add ? VAdd : o == Sub ? VSub : o == Mul ? VMul : o == Div ? VDiv : o == And ? VAnd : o == Or ? VOr : VXor; }

  void build(const Item &t) {
    const Ins &i = t.i;
    if (t.red >= 0) {
      Redn &d = red[(size_t)t.red];
      Ref v = value(i.a, d.cls);
      d.v = d.op >= RedMax ? extreme(d.op, d.v, v, holds(4)) : vec(i.op == Sub ? VSub : vop(i.op), d.cls, d.v, v);
      return;
    }
    if (i.op == Store) return store(t);
    if (i.op == Load) {
      lane[i.to] = load(t);
      return;
    }
    if (info[i.to].k == Lin || t.skip) return;   // (made where it is used)
    if (t.high >= 0) {
      const High h = highs[(size_t)t.high];
      Ref x = value(h.x, W), c = h.y ? value(h.y, W) : fixed(2, (uint64_t)h.c), v = vec(VMulh, W, x, c, h.uns);
      if (h.add) v = vec(VAdd, W, v, vec(VShr, W, vec(VSub, W, x, v), 0, 1));
      if (h.half) v = vec(VAdd, W, v, vec(VShr, W, vec(VMul, W, x, c), 0, 15));
      if (h.round) v = vec(VAdd, W, v, fixed(2, (uint64_t)(int64_t)h.round));
      if (h.sh) v = vec(h.half || h.round || !h.uns ? VSar : VShr, W, v, 0, h.sh);
      if (h.less) v = vec(VSub, W, v, x);
      lane[i.to] = v;
      return;
    }
    const uint8_t e = i.cls;
    Ref r = 0;
    switch (i.op) {
      case Add: case Sub: case Div: case And: case Or: case Xor: {
        Ref a = value(i.a, e), b = value(i.b, e);
        r = vec(vop(i.op), e, a, b);
        break;
      }
      case Mul: {
        Ref a = value(i.a, e), b = value(i.b, e);
        if (isfp(e) || nb == 2) {
          r = vec(VMul, e, a, b);
          break;
        }
        if (e == L) {
          r = product64(a, b, half(i.a), half(i.b));
          break;
        }
        if (vs >= 32 || opt.rvv) {
          r = vec(VMull, W, a, b);
          break;
        }
        // (SSE2 has the products of the lanes 0 and 2)
        Ref even = vec(VMul, W, a, b), odd = vec(VMul, W, vecx(X, VShr, L, a, 0, 32), vecx(X, VShr, L, b, 0, 32));
        r = vec(VUnpk, W, vec(VShuf, W, even, 0, 8), vec(VShuf, W, odd, 0, 8), 4);
        break;
      }
      case Neg: {
        // -(a condition, as 0 or 1) is the comparison's own mask (a choice made with bits: b ^ ((a ^ b) & -c))
        Ref c = i.a;
        if (const Ins *d = e == W && c > 0 && info[c].k == Lane ? def(c) : nullptr; d && d->op == Ext && d->a > 0) c = d->a;
        if (e == W && c > 0 && info[c].k == Mask && !info[c].flip) {
          r = narrow(lane[c], info[c].mw, nb);
          break;
        }
        Ref a = value(i.a, e);
        if (isfp(e)) r = vec(VXor, e, a, fixed(width(e), e == S ? 0x80000000u : 1ull << 63));
        else r = vec(VSub, e, steady(f.number(0), e), a);
        break;
      }
      case Sar:
        if (e == L && !range64(i.a).lo >= 0 && !opt.avx512 && !lowly[(size_t)i.to]) {   // (AVX2 has no such shift: the sign of the bit that was the top one is spread)
          const int k = (int)(f.num(i.b) & 63);
          r = value(i.a, e);
          if (!k) break;
          Ref top = fixed(8, 1ull << (63 - k));
          r = vec(VSub, L, vec(VXor, L, vec(VShr, L, r, 0, k), top), top);
          break;
        }
        // fall through
      case Shl: case Shr: r = vec(i.op == Shl ? VShl : i.op == Shr || (e == L && (range64(i.a).lo >= 0 || lowly[(size_t)i.to])) || (e == W && nb == 2 && range(i.a).lo >= 0) ? VShr : VSar, e, value(i.a, e), 0, (int32_t)(f.num(i.b) & (e == W ? 31 : 63))); break;
      case Cast: r = value(i.a, i.acls); break;
      case Ext: {
        if (kept(i)) {
          r = lane[i.a];
          break;
        }
        Ref a = value(i.a, W);
        // (the range of a says that the bytes above are already those of the extension: a minimum of bytes, say, or a cast of a cast)
        const bool fits = i.size < 4 && within(range(i.a), i.size, i.sign);
        if (nb == 2 && i.size == 1 && !fits) r = i.sign ? vec(VSar, W, vec(VShl, W, a, 0, 8), 0, 8) : vec(VAnd, W, a, fixed(2, 0xff));
        else if (nb < 4) r = a;
        else {
          if (i.size < 4 && !fits) a = i.sign ? vec(VSar, W, vec(VShl, W, a, 0, 32 - 8 * i.size), 0, 32 - 8 * i.size) : vec(VAnd, W, a, fixed(4, i.size == 1 ? 0xff : 0xffff));
          r = widen(a, 4, width(e), i.sign);
        }
        break;
      }
      case Sitof: r = vec(VCvt, e, value(i.a, W), 0, e == D ? 0 : 1); break;
      case Ftosi: r = vec(VCvt, e, value(i.a, i.acls), 0, i.acls == S ? 3 : 2 | (holds(8) == Y ? 16 : 0)); break;
      case Exts: r = vec(VCvt, e, value(i.a, S), 0, 4); break;
      case Fsqrt: r = vec(VSqrt, e, value(i.a, e)); break;
      case Fround: r = vec(VRound, e, value(i.a, e), 0, i.cc); break;
      case Fmin: case Fmax: r = vec(VFminmax, e, value(i.a, e), value(i.b, e), i.op == Fmax); break;
      case Truncd: r = vec(VCvt, e, value(i.a, D), 0, 5 | (holds(8) == Y ? 16 : 0)); break;
      case Cmp: {
        Ref a = value(i.a, i.acls), b = value(i.b, i.acls);
        uint8_t cc = i.cc;
        if (isfp(i.acls)) {
          if (cc == CcA || cc == CcAE) std::swap(a, b), cc = cc == CcA ? CcB : CcBE;
          r = vec(VCmpf, i.acls, a, b, cc == CcB ? 1 : cc == CcBE ? 2 : cc == CcFE ? 0 : cc == CcFNE ? 4 : cc == CcP ? 3 : 7);
          break;
        }
        bool uns = cc == CcB || cc == CcAE || cc == CcBE || cc == CcA;
        if (nb < 4) uns = !within(range(i.a), nb, true) || !within(range(i.b), nb, true);
        if (uns && !opt.rvv && cc != CcE && cc != CcNE) {
          Ref top = fixed(width(i.acls), 1ull << (8 * width(i.acls) - 1));
          a = vec(VXor, i.acls, a, top);
          b = vec(VXor, i.acls, b, top);
        }
        if (cc == CcE || cc == CcNE) r = vec(VEq, i.acls, a, b);
        else if (cc == CcL || cc == CcGE || cc == CcB || cc == CcAE) r = vec(VGt, i.acls, b, a, opt.rvv && uns);
        else r = vec(VGt, i.acls, a, b, opt.rvv && uns);
        break;
      }
      case Select: {
        const int w = width(e);
        Ref x, y;
        if (int k = picks(t, x, y); k >= 0 && !opt.rvv) {
          if (nb < 4) k = (k & 1) | (within(range(x), nb, false) && within(range(y), nb, false) ? 2 : 0);
          if (nb == 2 && k >= 2 && within(range(x), 2, true) && within(range(y), 2, true)) k -= 2;
          if (vs >= 32 || (nb == 1 && k >= 2) || (nb == 2 && k < 2)) {   // (SSE2 has two of them)
            r = vec(VMinmax, W, value(x, W), value(y, W), k);
            break;
          }
        }
        M m = t.sel >= 0 ? mask(t.sel, t.rel, w) : cond(i.aux, w);
        Ref a = value(i.a, e), b = value(i.b, e);
        r = choose(m, w, a, b, zero(i.a), zero(i.b));
        break;
      }
    }
    lane[i.to] = r;
  }

  // Do all accesses have elements of one or two bytes, and does no value need more than those of its bits?
  int small() {
    int z = 0;
    for (const Item &t : items) {
      const Ins &i = t.i;
      if (t.g || t.sel >= 0 || t.red >= 0) return 4;
      if (t.acc >= 0) {
        if (i.size > 2 || i.cls != W || (z && z != i.size)) return 4;
        z = i.size;
      }
    }
    if (!z) return 4;
    for (const Item &t : items) {
      const Ins &i = t.i;
      if (i.to > 0 && info[i.to].k == Lin) continue;
      for (Ref r : {i.op == Load ? 0 : i.a, i.op == Store || i.op == Shl ? 0 : i.b})
        if (r > 0 && info[r].k == Lin) return 4;
      if (i.cls != W) return 4;
      switch (i.op) {
        case Load: case Store: case Add: case Sub: case And: case Or: case Xor: case Neg: break;
        case Mul: if (z != 2) return 4; break;
        case Shl: if (z != 2 || (uint64_t)f.num(i.b) > 15) return 4; break;
        case Ext: if (i.size < z) return 4; break;
        default: return 4;
      }
    }
    return z;
  }

  // -R: a line for each loop, on the standard error output: with -g its place in the source
  void report(int32_t H, bool ok) {
    std::string s;
    int32_t l = f.blk[H].loc;
    for (const Ins &i : f.blk[H].ins) l = l ? l : i.loc;
    auto line = [&](int32_t x) { return "line " + std::to_string(f.locs[(size_t)x].first); };
    s = "pathb-cg: " + f.name + ": " + (l ? line(l) + ": " : "");
    if (ok) s += "loop vectorized: " + std::to_string(vf) + " elements in " + std::to_string(zmm ? 64 : vs) + " bytes\n";
    else s += std::string("loop not vectorized: ") + (why ? why : "a loop of a form that is not looked at") + (whyloc && whyloc != l ? " (" + line(whyloc) + ")" : "") + "\n";
    fputs(s.c_str(), stderr);
  }
  bool loop(int32_t H) {
    const size_t ntmp = f.tmp.size();
    why = nullptr;
    bool ok;
    if (opt.dispatch && opt.arch == R64) {
      // riscv64: the V extension behind a test of __pathb_rvv, and the scalar loop without it
      opt.avx = opt.rvv = gate = true;
      ok = find(H);
      if (opt.report) report(H, ok);
      if (ok) make(H);
      else f.tmp.resize(ntmp);
      return ok;
    }
    if (opt.dispatch) {
      // with AVX2, when that gives vectors of 32 bytes (make puts the test before them); else as without
      opt.avx = gate = true;
      ok = find(H);
      if (!ok) {
        f.tmp.resize(ntmp);
        why = nullptr, whyloc = 0;
        opt.avx = gate = false;
        ok = find(H);
      }
    } else
      ok = find(H);
    if (opt.report) report(H, ok);
    if (ok) {
      make(H);
      if (gate) {
        const size_t made = f.tmp.size();
        opt.avx = gate = false;
        why = nullptr, whyloc = 0;
        if (find(H)) make(H);
        else f.tmp.resize(made);
      }
      return true;
    }
    f.tmp.resize(ntmp);   // (those of the attempt)
    return false;
  }

  int32_t P = 0, T = 0;
  uint8_t cc = 0, k = W;   // the loop goes on while first CC bound, of class K
  const char *refused(const Ins &i) const {
    switch (i.op) {
      case Call: return f.roots ? "a call (of sqrt, which may set errno: -fno-math-errno)" : "a call";
      case Load: return "a load of this size";
      case Store: return "a store of this size";
      case Mul: return "a product of 64-bit integers";
      case Sar: return "a signed shift of a 64-bit integer";
      case Div: case Rem: case Udiv: case Urem: return "a division by what is no constant";
      case Shl: case Shr: case Rol: return "a shift by what is no constant";
      case Ftoui: case Uitof: case Ftosi: case Sitof: return "a conversion between floats and unsigned or 64-bit integers";
      case Vload: return "a volatile access";
    }
    return "an operation without a vector instruction, or on a value that is no element";
  }
  bool find(int32_t H) {
    int32_t B;
    bool one = true;   // the loop goes on when its test holds
    {
      Blk &h = f.blk[H];
      if (h.cold || h.pad >= 0 || h.jt != Jnz || h.pred.size() != 2 || h.phi.empty() || h.phi.size() > 8 || h.s1 == h.s2) return no("no counted loop with one test");
      auto back = [&](int32_t p) { return f.blk[H].dpre <= f.blk[p].dpre && f.blk[p].dpre < f.blk[H].dpost; };
      if (back(h.pred[0]) == back(h.pred[1])) return false;
      T = back(h.pred[0]) ? h.pred[0] : h.pred[1];
      P = T == h.pred[0] ? h.pred[1] : h.pred[0];
      if (T == H || f.blk[T].jt != Jjmp) return no("no single test at its start");
    }
    const Ins *cmp = nullptr;
    in.assign(f.tmp.size(), 0);
    fixes.clear();
    for (const Phi &p : f.blk[H].phi) in[p.to] = 1;
    for (const Ins &i : f.blk[H].ins) {
      if (i.op == Nop) continue;
      if (i.op == Cmp && i.to == f.blk[H].jarg) {
        cmp = &i;
        continue;
      }
      // what does not change goes to N (H is done once at least)
      switch (i.op) {
        case Add: case Sub: case Neg: case Mul: case Mulh: case Div: case Rem: case Udiv: case Urem: case And: case Or: case Xor: case Sar: case Shr: case Shl: case Ext: case Cmp:
          break;
        default: return no("a loop test that reads memory or calls", i.loc);
      }
      if (cmp || (i.a > 0 && in[i.a]) || (i.b > 0 && in[i.b])) return no("a loop test that is more than a comparison", i.loc);
      fixes.push_back(i.to);
    }
    if (!cmp || cmp->to != f.blk[H].jarg || isfp(cmp->acls)) return no("no comparison of integers as its test");
    // the blocks of the body: what comes to T without H
    body.assign(1, T);
    for (size_t q = 0; q < body.size(); q++) {
      const Blk &x = f.blk[body[q]];
      if (x.eh >= 0 || x.pad >= 0 || (x.jt != Jjmp && x.jt != Jnz)) return no(x.jt == Jtab ? "a switch" : "a call that may throw, or a way out", x.loc);
      for (int32_t p : x.pred)
        if (p != H && std::find(body.begin(), body.end(), p) == body.end()) body.push_back(p);
      if (body.size() > 64) return no("more than 64 blocks");
    }
    std::sort(body.begin(), body.end(), [&](int32_t a, int32_t b) { return f.blk[a].rpo < f.blk[b].rpo; });
    B = body[0];
    bool ok = true, inner = false;
    for (int32_t b : body) inner = inner || f.blk[b].loop != H;
    if (inner) return no("a loop in it");
    for (int32_t b : body)
      f.blk[b].succs([&](int32_t s) {
        if (s == H ? b != T : f.blk[s].rpo <= f.blk[b].rpo || std::find(body.begin(), body.end(), s) == body.end()) ok = false;
      });
    if (!ok || f.blk[B].pred.size() != 1 || (f.blk[H].s1 != B && f.blk[H].s2 != B)) return no("a second way out");
    one = f.blk[H].s1 == B;
    loc = f.blk[H].loc;

    info.assign(f.tmp.size(), Info());
    ind.clear(), red.clear(), acc.clear(), checks.clear(), of.clear(), offs.clear();
    nb = 4;
    in[cmp->to] = 1;
    for (int32_t b : body) {
      for (const Phi &p : f.blk[b].phi) in[p.to] = 1;
      for (const Ins &i : f.blk[b].ins)
        if (i.op != Nop && i.to > 0) in[i.to] = 1;
    }

    for (const Phi &p : f.blk[H].phi) {
      size_t q = p.blk[0] == T ? 0 : 1;
      Ref l = p.arg[q], init = p.arg[1 - q];
      const Ins *d = def(l);
      if (d && d->op == Add && d->a == p.to && f.isnum(d->b) && !isfp(p.cls) && d->cls == p.cls) {
        int64_t c = p.cls == W ? (int64_t)(int32_t)f.num(d->b) : f.num(d->b);
        if (c > 1 << 20 || c < -(1 << 20)) return no("a step that is too large");
        ind.push_back({p.to, init, c, p.cls});
        set(p.to, c);
      } else {
        info[p.to].k = Red;
        info[p.to].red = (int)red.size();
        Redn r;
        r.phi = p.to;
        r.init = init;
        r.latch = l;
        r.cls = p.cls;
        red.push_back(r);
      }
    }
    // the test: first cc n
    cc = one ? cmp->cc : invert(cmp->cc), k = cmp->acls;
    Ref n = cmp->b;
    first = cmp->a;
    if (first <= 0 || info[first].k != Lin) {
      static const uint8_t Swap[16] = {0, 0, CcA, CcBE, CcE, CcNE, CcAE, CcB, 0, 0, 0, 0, CcG, CcLE, CcGE, CcL};
      std::swap(first, n);
      cc = Swap[cc & 15];
    }
    if (first <= 0 || info[first].k != Lin || !n || (n > 0 && in[n]) || (n < 0 && !f.isnum(n) && k != L) || f.tmp[first].cls != k || (n > 0 && f.tmp[n].cls != k && k == L)) return no("a bound that is not known before the loop");
    step = info[first].coef;
    const int64_t size = step < 0 ? -step : step;
    if (!size || (size & (size - 1))) return no("a step that is no power of two");
    bool isfirst = false;
    for (Ind &d : ind)
      if (d.phi == first) from = d.init, isfirst = true;
    if (!isfirst) return no("a test of something else than its counter");
    bound = n;
    const bool up = cc == CcL || cc == CcLE || cc == CcB || cc == CcBE, down = cc == CcG || cc == CcGE || cc == CcA || cc == CcAE;
    if (step > 0 ? !up && cc != CcNE : !down && cc != CcNE) return no("a test against the direction of its counter");
    if (cc == CcNE && k == W && size != 1) return no("a counter that is compared with != and has a step");
    sgn = cc == CcL || cc == CcLE || cc == CcG || cc == CcGE;
    safe = cc != CcNE;

    if (!flatten(H, T)) return no("a value that goes on from one iteration to the next (a sum of floats: -fassociative-math)");
    join();
    drop();
    if (gathers()) drop();   // (the addresses)
    for (Item &t : items)
      if (!classify(t)) return no(refused(t.i), t.i.loc);
    for (const Guard &g : guards)
      if (g.c && !operand(g.c, W)) return no("a condition that is not of its elements");
    if (acc.empty()) return no("no memory");
    bool writes = false;
    for (const Acc &a : acc) writes = writes || a.store;
    if (!writes && red.empty()) return no("no result");
    // A sum of floats waits for its last add: one vector a step runs at the add's latency, whatever the loads could feed. Such a loop
    // (without stores) takes two vectors a step, with a sum each (make, V2). Small unconditional store loops without reductions also benefit from 2x unrolling.
    pairwise = false;
    for (const Redn &d : red) pairwise = pairwise || (!writes && !opt.rvv && isfp(d.cls));
    if (!pairwise && !opt.zmm && writes && red.empty() && guards.size() == 1 && acc.size() >= 2 && !opt.rvv && items.size() <= 12 && profitable(opt, {8, 80, 1})) pairwise = true;
    std::vector<int> was;
    for (const Acc &a : acc) was.push_back(a.g);
    const int z = opt.rvv && red.empty() ? small() : 4;
    ranges();
    for (int narrow : {1, 2, 4}) {
      nb = 4;
      if (opt.rvv && narrow != 4 ? narrow != z : !narrows(narrow)) continue;
      for (int bytes : {64, 32, 16}) {
        if (bytes >= 32 && (!opt.avx || opt.rvv)) continue;
        if (bytes < 32 && gate && !opt.rvv) continue;
        nb = narrow;
        for (size_t q = 0; q < acc.size(); q++) acc[q].g = was[q];
        if (plan(bytes)) return true;
      }
    }
    return no("64-bit products (needs -mavx2)");
  }

  bool pairwise = false;   // two vectors a step
  void make(int32_t H) {
    int32_t N = newblk();
    C = newblk();
    Q = newblk(), V = newblk();
    int32_t R = newblk();
    if (vs >= 32) f.blk[Q].wide = f.blk[V].wide = f.blk[R].wide = H + 1, f.blk[R].zero = true;
    auto to = [&](int32_t b, Ref c, int32_t s1, int32_t s2) {
      f.blk[b].jt = Jnz, f.blk[b].jarg = c, f.blk[b].s1 = s1, f.blk[b].s2 = s2;
    };
    // N
    if (f.blk[P].s1 == H) f.blk[P].s1 = N;
    if (f.blk[P].s2 == H) f.blk[P].s2 = N;
    for (int32_t &t : f.blk[P].tab)
      if (t == H) t = N;
    at = N;
    for (Ref r : fixes) {
      Tmp &t = f.tmp[r];
      Ins i = f.blk[H].ins[(size_t)t.ins];
      f.blk[H].ins[(size_t)t.ins].op = Nop;
      t.blk = N, t.ins = (int32_t)f.blk[N].ins.size();
      f.blk[N].ins.push_back(i);
    }
    Ref i0 = from, n = bound;
    to(N, test(cc, k, i0, n), C, H);
    // C
    at = C;
    mc.assign(f.tmp.size(), 0);
    for (Ind &d : ind) {
      d.x0 = d.cls == L ? d.init : ext(d.init, L, sgn);
      if (d.x0 > 0 && f.tmp[d.x0].cls == W) d.x0 = ext(d.x0, L, sgn);
      mc[d.phi] = d.x0;
      if (d.phi == first) i0 = d.x0;
    }
    Ref ok = 0;
    if (k == W && cc == CcNE) n = step > 0 ? op(Sub, W, n, from) : op(Sub, W, from, n), i0 = 0;
    n = k == L ? n : ext(n, L, sgn);
    Ref trip = !i0 ? n : step > 0 ? op(Sub, L, n, i0) : op(Sub, L, i0, n);
    const bool strict = cc == CcL || cc == CcB || cc == CcG || cc == CcA;
    const int64_t size = step < 0 ? -step : step;
    if (int sh = __builtin_ctzll((uint64_t)size)) {
      if (cc == CcNE) ok = test(CcE, L, op(And, L, trip, f.number(size - 1)), f.number(0));
      else if (strict) trip = op(Add, L, trip, f.number(-1));
      trip = op(Shr, L, trip, f.number(sh));
      if (cc != CcNE) trip = op(Add, L, trip, f.number(1));
    } else if (!strict && cc != CcNE) trip = op(Add, L, trip, f.number(1));
    Ref vt = op(And, L, trip, f.number(-vf));
    auto both = [&](Ref t) { ok = ok ? op(And, W, ok, t) : t; };
    const int32_t C0 = C;
    if (!checks.empty() || !pairs.empty() || !tables.empty()) {   // (a short loop is not to wait for all of the tests)
      C = newblk();
      to(at, test(CcNE, L, vt, f.number(0)), C, H);
      at = C;
    } else
      both(test(CcNE, L, vt, f.number(0)));
    for (const Off &o : offs) {
      Ref x = clone(o.x, mc);
      both(test(CcE, L, ext(op(Add, W, x, f.number(o.c)), L, o.sign), op(Add, L, ext(x, L, o.sign), f.number(o.c))));
    }
    for (const Check &c : checks) {   // its last value in the vector loop
      Ref v0 = ext(clone(c.r, mc), L, c.sign), last = op(Add, L, v0, op(Mul, L, op(Add, L, vt, f.number(-1)), f.number(c.coef)));
      both(test(CcE, L, last, ext(last, L, c.sign)));
      if (k == L) both(test(CcBE, L, vt, f.number(INT32_MAX)));
    }
    // [x, x + lx) and [y, y + ly) are apart when y - x + ly - 1 is not below lx + ly - 1, without a sign
    auto length = [&](const Acc &a, int64_t more) {
      int64_t c = a.coef < 0 ? -a.coef : a.coef;
      return op(Add, L, op(Mul, L, vt, f.number(c)), f.number(a.size - c + more));
    };
    for (const Pair &p : pairs) {
      const Acc &a = acc[(size_t)p.first], &b = acc[(size_t)p.second];
      auto lowest = [&](const Acc &z) {
        Ref x = clone(z.at, mc);
        return z.coef > 0 ? x : op(Add, L, x, op(Mul, L, op(Add, L, vt, f.number(-1)), f.number(z.coef)));
      };
      Ref less = length(b, p.hi - p.lo - 1);
      Ref most = p.lo == p.hi && a.coef == a.size && b.coef == b.size && a.size == b.size ? op(Add, L, op(Shl, L, vt, f.number(__builtin_ctz((unsigned)a.size) + 1)), f.number(-1)) : op(Add, L, less, length(a, 0));
      Ref x = lowest(a), y = lowest(b);
      if (p.lo) y = op(Add, L, y, f.number(p.lo));
      both(test(CcAE, L, op(Add, L, op(Sub, L, y, x), less), most));
    }
    for (const Table &g : tables)   // (apart from each store: as above)
      for (const Acc &a : acc) {
        if (!a.store) continue;
        Ref x = clone(a.at, mc);
        if (a.coef < 0) x = op(Add, L, x, op(Mul, L, op(Add, L, vt, f.number(-1)), f.number(a.coef)));
        const Ref y = f.addcon(Con{g.sym, false, false, 0});
        both(test(CcAE, L, op(Add, L, op(Sub, L, y, x), f.number(g.size - 1)), op(Add, L, length(a, 0), f.number(g.size - 1))));
      }
    if (gate) {
      Ins i;
      i.op = Load;
      i.size = 4;
      i.a = f.addcon(Con{opt.avxsym, opt.pic, false, 0});
      both(test(CcNE, W, put(i, W), f.number(0)));
    }
    to(C, ok, Q, H);
    // Q and V
    f.blk[Q].jt = Jjmp;
    f.blk[Q].s1 = V;
    size_t was = f.tmp.size();
    mc.resize(was, 0);
    mv.assign(was, 0);
    lane.assign(was, 0);
    same.clear(), walks.clear(), twos.clear();
    wait.assign(acc.size(), 0);
    for (Ind &d : ind) mv[d.phi] = d.x = f.newtmp(L);
    Ref cnt = f.newtmp(L);
    at = Q;
    for (Redn &d : red) {
      d.v0 = d.op >= RedMax ? steady(d.init, W) : fixed(4, d.op == And ? ~0ull : 0);
      const uint8_t c = holds(width(d.cls));
      if (d.op < RedMax && c == Y && holds(4) == X) d.v0 = fixed(8, d.op == And ? ~0ull : 0);
      d.v = f.newtmp(c);
      f.blk[V].phi.push_back({d.v, c, {Q, V}, {d.v0, 0}});
    }
    at = V;
    lows();
    for (const Item &t : items) {
      loc = t.i.loc;
      build(t);
      if (t.i.op == Store) twos.clear();
    }
    loc = f.blk[H].loc;
    for (size_t i = 0; i < red.size(); i++) f.blk[V].phi[i].arg[1] = red[i].v;
    for (Ind &d : ind) {
      d.x2 = op(Add, L, d.x, f.number(d.step * vf));
      f.blk[V].phi.push_back({d.x, L, {Q, V}, {d.x0, d.x2}});
    }
    for (Walk &w : walks) {
      w.x2 = op(Add, L, w.x, f.number(w.coef * vf));
      f.blk[V].phi.push_back({w.x, L, {Q, V}, {w.x0, w.x2}});
    }
    Ref c2 = op(Add, L, cnt, f.number(-vf));   // (counts down to 0)
    f.blk[V].phi.push_back({cnt, L, {Q, V}, {vt, c2}});
    to(V, test(CcNE, L, c2, f.number(0)), V, R);
    if (pairwise) {
      // V2 is V twice. The second copy starts from what the first left, but each has its own sums, which M joins. V then runs once, for
      // a vector that is left, and R takes what it needs from M or from V.
      const int32_t V2 = newblk(), M = newblk();
      f.blk[V2].wide = f.blk[M].wide = f.blk[V].wide;
      at = C;
      const Ref vt2 = op(And, L, vt, f.number(-2 * vf));
      const Ref pairs = test(CcNE, L, vt2, f.number(0)), odd = test(CcNE, L, op(Sub, L, vt, vt2), f.number(0));
      to(Q, pairs, V2, M);
      const std::vector<Phi> phis = f.blk[V].phi;
      const std::vector<Ins> body = f.blk[V].ins;
      const Ref last = f.blk[V].jarg;
      const size_t nt = f.tmp.size(), nr = red.size();
      std::vector<Ref> ma(nt, 0), mb(nt, 0), mm(nt, 0);
      auto in = [&](const std::vector<Ref> &m, Ref r) { return r > 0 && (size_t)r < nt && m[r] ? m[r] : r; };
      auto copy = [&](std::vector<Ref> &m, bool test) {
        for (Ins i : body) {
          if (i.op == Nop || (i.to == last && !test)) continue;
          i.a = in(m, i.a), i.b = in(m, i.b);
          if (i.op == Select || i.op == Maskload || i.op == Maskstore) i.aux = in(m, i.aux);
          if (i.to > 0) i.to = m[i.to] = f.newtmp(f.tmp[i.to].cls);
          f.blk[V2].ins.push_back(i);
        }
      };
      for (const Phi &p : phis) ma[p.to] = f.newtmp(p.cls);
      copy(ma, false);
      for (size_t k = 0; k < phis.size(); k++) mb[phis[k].to] = k < nr ? f.newtmp(phis[k].cls) : in(ma, phis[k].arg[1]);
      copy(mb, true);
      for (size_t k = 0; k < phis.size(); k++) {
        const Phi &p = phis[k];
        const Ref init = p.to == cnt ? vt2 : p.arg[0], next = p.arg[1];
        f.blk[V2].phi.push_back({ma[p.to], p.cls, {Q, V2}, {init, in(k < nr ? ma : mb, next)}});
        if (k < nr) f.blk[V2].phi.push_back({mb[p.to], p.cls, {Q, V2}, {init, in(mb, next)}});
      }
      to(V2, in(mb, last), V2, M);
      // M
      at = M;
      for (size_t k = 0; k < phis.size(); k++) {
        const Phi &p = phis[k];
        const Ref a = f.newtmp(p.cls);
        f.blk[M].phi.push_back({a, p.cls, {Q, V2}, {p.arg[0], in(k < nr ? ma : mb, p.arg[1])}});
        mm[p.to] = a;
        if (k >= nr) continue;
        const Ref b = f.newtmp(p.cls);
        f.blk[M].phi.push_back({b, p.cls, {Q, V2}, {p.arg[0], in(mb, p.arg[1])}});
        mm[p.to] = red[k].op >= RedMax ? extreme(red[k].op, a, b, p.cls) : vecx(p.cls, vop(red[k].op), red[k].cls, a, b);
      }
      to(M, odd, V, R);
      // V, once
      f.blk[V].phi.clear();
      for (Ins &i : f.blk[V].ins) {
        if (i.to == last) i = Ins();
        i.a = in(mm, i.a), i.b = in(mm, i.b);
      }
      f.blk[V].jt = Jjmp, f.blk[V].jarg = 0, f.blk[V].s1 = R, f.blk[V].s2 = -1;
      for (size_t k = 0; k < nr; k++) {
        const Ref t = f.newtmp(phis[k].cls);
        f.blk[R].phi.push_back({t, phis[k].cls, {M, V}, {mm[phis[k].to], red[k].v}});
        red[k].v = t;
      }
      for (Ind &d : ind) {
        const Ref t = f.newtmp(L);
        f.blk[R].phi.push_back({t, L, {M, V}, {mm[d.x], d.x2}});
        d.x2 = t;
      }
    }
    // R
    at = R;
    for (Redn &d : red) {
      const int w = width(d.cls);
      auto with = [&](Ref a, Ref b) { return d.op >= RedMax ? extreme(d.op, a, b, X) : vecx(X, vop(d.op), d.cls, a, b); };
      Ref v = d.v;
      int m = vf;
      if (holds(w) == Y) v = with(vecx(X, VHalf, L, v), vecx(X, VHalf, L, v, 0, 1)), m /= 2;
      for (; opt.rvv && m > 1; m /= 2) v = with(v, vecx(X, VSlide, d.cls, v, 0, m / 2));
      if (m * w == 16) v = with(v, vecx(X, VShuf, W, v, 0, 0xee)), m /= 2;
      if (m == 2) v = with(v, vecx(X, VShuf, W, v, 0, 0x55));
      d.end = vecx(X, VLow, d.cls, v);
      if (d.op < RedMax) d.end = op(d.op, d.cls, d.end, d.init);
    }
    for (Ind &d : ind) d.end = d.cls == L ? d.x2 : ext(d.x2, W, false);
    f.blk[R].jt = Jjmp;
    f.blk[R].s1 = H;
    // H
    for (Phi &p : f.blk[H].phi) {
      size_t q = p.blk[0] == T ? 1 : 0;
      Ref init = p.arg[q], end = 0;
      for (Ind &d : ind)
        if (d.phi == p.to) end = d.end;
      for (Redn &d : red)
        if (d.phi == p.to) end = d.end;
      if (gate) {   // (below)
        const Ref e = f.newtmp(p.cls);
        Phi j{e, p.cls, {N, C, R}, {init, init, end}};
        if (C0 != C) j.blk.push_back(C0), j.arg.push_back(init);
        joins.push_back(j);
        p.arg[q] = e;
        continue;
      }
      p.blk[q] = N;
      p.blk.push_back(C), p.arg.push_back(init);
      if (C0 != C) p.blk.push_back(C0), p.arg.push_back(init);
      p.blk.push_back(R), p.arg.push_back(end);
    }
    if (gate) {
      // -Yd: all that comes to H from here passes one block, E, which is H's one way in again: loop() looks at H once more
      // for the vectors of 16 bytes, which run where __pathb_avx2 is 0 and take what the wide ones leave
      const int32_t E = newblk();
      f.blk[E].phi = joins;
      joins.clear();
      f.blk[E].jt = Jjmp, f.blk[E].s1 = H, f.blk[E].s2 = -1;
      for (int32_t b : {N, C0, C, R}) {
        if (f.blk[b].s1 == H) f.blk[b].s1 = E;
        if (f.blk[b].s2 == H) f.blk[b].s2 = E;
      }
      for (Phi &p : f.blk[H].phi) p.blk[p.blk[0] == T ? 1 : 0] = E;
      for (int32_t &p : f.blk[H].pred)
        if (p == P) p = E;
      f.blk[E].pred = {N, C, R};
      if (C0 != C) f.blk[E].pred.push_back(C0);
    }
  }
  std::vector<Phi> joins;
};

}  // namespace

// (a check in a loop's condition that was found to hold leaves a jump there)
bool heads(Fn &f) {
  bool any = false;
  for (int32_t h : f.order)
    for (;;) {
      Blk &b = f.blk[h];
      const int32_t s = b.s1;
      if (b.loop != h || b.jt != Jjmp || b.eh >= 0 || s == h || f.blk[s].pred.size() != 1 || f.blk[s].loop != h || !f.blk[s].phi.empty() || f.blk[s].pad >= 0 || f.blk[s].eh >= 0) break;
      Blk &o = f.blk[s];
      b.ins.insert(b.ins.end(), o.ins.begin(), o.ins.end());
      b.jt = o.jt, b.jarg = o.jarg, b.loc = o.loc, b.s1 = o.s1, b.s2 = o.s2, b.tab = o.tab;
      o = Blk();
      b.succs([&](int32_t x) {
        for (int32_t &q : f.blk[x].pred)
          if (q == s) q = h;
        for (Phi &p : f.blk[x].phi)
          for (int32_t &q : p.blk)
            if (q == s) q = h;
      });
      any = true;
    }
  return any;
}

bool vectorize(Fn &f, const Options &opt) {
  if (!opt.vec || opt.nofp) return false;
  Vectorizer v(f, opt);
  bool any = false;
  std::vector<int32_t> h;
  for (int32_t b : f.order)
    if (f.blk[b].loop == b) h.push_back(b);
  for (int32_t b : h) any = v.loop(b) || any;
  return any;
}

}  // namespace cg
