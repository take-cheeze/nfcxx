// Floats: the C library's fmin, fmax, sqrt and (with AVX) rint, floor, ceil and trunc as instructions (-M), and comparisons whose result the values' ranges give, as those of the
// check in front of a conversion to an integer (scripts/pathb-ssa-qbe.rb, float_to_int_lines) when the value was clamped before. Without
// the calls and the branches the loop vectorizer can take such a body.
//
// fmin(x, y) gives the other argument for a NaN; minss and Fmin give the second. So a call is one where an argument is known to be no NaN, which
// goes second. sqrt sets errno for what is below 0: it is an instruction where the argument is known not to be, or with -Me (-fno-math-errno).
#include <algorithm>
#include <cmath>

#include "ir.h"

namespace cg {
namespace {

struct Ranges {
  const Module &m;
  Fn &f;
  struct R {              // from lo to hi, or a NaN
    double lo = -INFINITY, hi = INFINITY;
    bool nan = true;
  };
  static bool below(const R &a, const R &b) { return a.hi < b.lo; }

  const Ins *def(Ref r) const {
    if (r <= 0 || f.tmp[r].ins < 0) return nullptr;
    return &f.blk[f.tmp[r].blk].ins[f.tmp[r].ins];
  }
  double number(Ref r, uint8_t c) const {
    if (c == S) {
      float x;
      const uint32_t b = (uint32_t)f.num(r);
      return memcpy(&x, &b, 4), x;
    }
    double x;
    const int64_t b = f.num(r);
    return memcpy(&x, &b, 8), x;
  }
  // of an integer of class W, as a signed number
  R integer(Ref r, int depth) const {
    if (f.isnum(r)) return {(double)(int32_t)f.num(r), (double)(int32_t)f.num(r), false};
    const R all{-2147483648.0, 2147483647.0, false};
    const Ins *d = def(r);
    if (!d || depth > 8 || f.tmp[r].cls != W) return all;
    if (d->op == Copy && d->a > 0 && f.tmp[d->a].cls == W) return integer(d->a, depth + 1);
    if (d->op == Cmp) return {0, 1, false};
    if ((d->op == Load || d->op == Ext) && d->size < 4) {
      const double n = d->size == 1 ? 256 : 65536;
      return d->sign ? R{-n / 2, n / 2 - 1, false} : R{0, n - 1, false};
    }
    if (d->op == And && f.isnum(d->b) && (int32_t)f.num(d->b) >= 0) return {0, (double)(int32_t)f.num(d->b), false};
    if (d->op == Add || d->op == Sub || d->op == Mul) return within(d->op, integer(d->a, depth + 1), integer(d->b, depth + 1), all);
    return all;
  }
  static R within(uint8_t op, const R &a, const R &b, const R &all) {   // (exact: all numbers are below 2^53)
    R r{0, 0, false};
    if (op == Mul) {
      const double p[4] = {a.lo * b.lo, a.lo * b.hi, a.hi * b.lo, a.hi * b.hi};
      r.lo = *std::min_element(p, p + 4), r.hi = *std::max_element(p, p + 4);
    } else
      r = op == Add ? R{a.lo + b.lo, a.hi + b.hi, false} : R{a.lo - b.hi, a.hi - b.lo, false};
    return r.lo < all.lo || r.hi > all.hi ? all : r;
  }
  // The bounds as numbers of class C, whatever way the result was rounded.
  static R rounded(R r, uint8_t c) {
    if (std::isnan(r.lo) || std::isnan(r.hi)) return R();
    if (c == S) {
      if (r.lo) r.lo = std::nextafter((float)r.lo, -INFINITY);
      if (r.hi) r.hi = std::nextafter((float)r.hi, INFINITY);
    } else {
      if (r.lo) r.lo = std::nextafter(r.lo, -INFINITY);
      if (r.hi) r.hi = std::nextafter(r.hi, INFINITY);
    }
    return r;
  }
  R of(Ref r, uint8_t c, int depth = 0) const {
    if (f.isnum(r)) {
      const double x = number(r, c);
      return std::isnan(x) ? R() : R{x, x, false};
    }
    const Ins *d = def(r);
    if (!d || depth > 8 || f.tmp[r].cls != c) return R();
    switch (d->op) {
      case Copy: return d->a ? of(d->a, c, depth + 1) : R();
      case Exts: return of(d->a, S, depth + 1);
      case Sitof: return d->acls == W ? rounded(integer(d->a, depth + 1), c) : rounded({-9223372036854775808.0, 9223372036854775808.0, false}, c);
      case Fmin: case Fmax: {   // a < b ? a : b: b where one is a NaN
        const R a = of(d->a, c, depth + 1), b = of(d->b, c, depth + 1);
        R r;
        r.nan = b.nan;
        if (d->op == Fmin) r.lo = std::min(a.lo, b.lo), r.hi = a.nan ? b.hi : std::min(a.hi, b.hi);
        else r.hi = std::max(a.hi, b.hi), r.lo = a.nan ? b.lo : std::max(a.lo, b.lo);
        return r;
      }
      case Fsqrt: {
        const R a = of(d->a, c, depth + 1);
        return {0, INFINITY, a.nan || a.lo < 0};
      }
      case Fround: {
        const R a = of(d->a, c, depth + 1);
        return {std::floor(a.lo), std::ceil(a.hi), a.nan};
      }
      case Div: {   // by what is never 0: finite numbers give no NaN
        const R a = of(d->a, c, depth + 1), b = of(d->b, c, depth + 1);
        if (a.nan || b.nan || !std::isfinite(a.lo) || !std::isfinite(a.hi) || !std::isfinite(b.lo) || !std::isfinite(b.hi) || (b.lo <= 0 && b.hi >= 0)) return R();
        const double p[4] = {a.lo / b.lo, a.lo / b.hi, a.hi / b.lo, a.hi / b.hi};
        R r;
        r.lo = *std::min_element(p, p + 4), r.hi = *std::max_element(p, p + 4), r.nan = false;
        return rounded(r, c);
      }
      case Mul:
        if (d->a == d->b) {
          const R a = of(d->a, c, depth + 1);
          const double top = std::max(std::fabs(a.lo), std::fabs(a.hi));
          R r = rounded({0, top * top, a.nan}, c);
          return r;
        }
        [[fallthrough]];
      case Add: case Sub: {
        const R a = of(d->a, c, depth + 1), b = of(d->b, c, depth + 1);
        R r;
        const bool finite = std::isfinite(a.lo) && std::isfinite(a.hi) && std::isfinite(b.lo) && std::isfinite(b.hi);
        if (d->op == Mul) {
          if (!finite) return R();
          const double p[4] = {a.lo * b.lo, a.lo * b.hi, a.hi * b.lo, a.hi * b.hi};
          r.lo = *std::min_element(p, p + 4), r.hi = *std::max_element(p, p + 4);
        } else if (d->op == Add) r.lo = a.lo + b.lo, r.hi = a.hi + b.hi;
        else r.lo = a.lo - b.hi, r.hi = a.hi - b.lo;
        r.nan = a.nan || b.nan || !finite;
        return rounded(r, c);
      }
    }
    return R();
  }
  // -1: not known; else what the comparison I of floats gives
  int decide(const Ins &i) const {
    if (!f.isnum(i.a) && !f.isnum(i.b)) return -1;   // (the checks are of constants)
    const R a = of(i.a, i.acls), b = of(i.b, i.acls);
    if (a.nan || b.nan) return -1;
    switch (i.cc) {
      case CcA: return a.lo > b.hi ? 1 : a.hi <= b.lo ? 0 : -1;
      case CcAE: return a.lo >= b.hi ? 1 : a.hi < b.lo ? 0 : -1;
      case CcB: return a.hi < b.lo ? 1 : a.lo >= b.hi ? 0 : -1;
      case CcBE: return a.hi <= b.lo ? 1 : a.lo > b.hi ? 0 : -1;
    }
    return -1;
  }
};

}  // namespace

bool fpmath(const Module &m, Fn &f) {
  const Options &opt = m.opt;
  if (opt.arch != X64 || opt.ia32 || opt.nofp) return false;
  Ranges g{m, f};
  bool any = false;
  for (int32_t bi : f.order)
    for (Ins &i : f.blk[bi].ins) {
      if (i.op == Cmp && isfp(i.acls)) {
        const int v = g.decide(i);
        if (v < 0) continue;
        i.op = Copy, i.cc = 0, i.acls = W, i.a = f.number(v), i.b = 0;
        any = true;
      }
      if (i.op != Call || !opt.math || i.a >= 0 || i.to <= 0 || !isfp(i.cls) || i.cls > D) continue;
      const Con &k = f.con[~i.a];
      const CallInfo &c = f.calls[i.aux];
      if (k.sym < 0 || k.v || c.env || c.variadic || c.rettype >= 0 || c.args.empty() || c.args.size() > 2) continue;
      std::string_view n = m.syms[k.sym];
      if (n.size() > 2 && n[0] == '"') n = n.substr(1, n.size() - 2);
      if (i.cls == S) {
        if (n.empty() || n.back() != 'f') continue;
        n.remove_suffix(1);
      }
      bool fits = true;
      for (const Arg &a : c.args) fits = fits && a.type < 0 && a.cls == i.cls;
      if (!fits) continue;
      Ref a = c.args[0].r, b = c.args.size() > 1 ? c.args[1].r : 0;
      uint8_t op;
      if (n == "sqrt" && !b) {
        if (!opt.noerrno && g.of(a, i.cls).lo < 0) {
          f.roots = true;
          continue;
        }
        op = Fsqrt;
      } else if (!b && opt.avx && (n == "rint" || n == "floor" || n == "ceil" || n == "trunc")) {   // (these set no errno)
        i.op = Fround, i.acls = i.cls, i.a = a, i.b = 0, i.aux = 0, i.cc = n == "rint" ? 4 : n == "floor" ? 9 : n == "ceil" ? 10 : 11;
        any = true;
        continue;
      } else if (b && (n == "fmin" || n == "fmax")) {
        if (g.of(b, i.cls).nan) {
          if (g.of(a, i.cls).nan) continue;
          std::swap(a, b);
        }
        op = n == "fmin" ? Fmin : Fmax;
      } else
        continue;
      i.op = op, i.acls = i.cls, i.a = a, i.b = b, i.aux = 0, i.cc = 0;
      any = true;
    }
  return any;
}

}  // namespace cg
