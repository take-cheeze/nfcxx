/* mrbrt_gem_math.c: the builtins of mruby-math (Math's functions), a part of the runtime (mrbrt_internal.h). mrbrt.c
 * #includes it; with -DMRBBC_SEPARATE_GEMS=1 it is an object of its own, which a build without the gem leaves out. */
#include "mrbrt_internal.h"

/* Math.gamma: the factorials that a double holds are exact, as CRuby's table has them; a negative whole number has no value */
static double math_gamma(double x) {
  if (x == 0.0) return signbit(x) ? -INFINITY : INFINITY;
  if (x == floor(x)) {
    if (x < 0) mrbbc_raise("Math::DomainError", "Numerical argument is out of domain - gamma");
    if (x <= 23.0) {
      double r = 1.0, k;
      for (k = 2.0; k < x; k += 1.0) r *= k;
      return r;
    }
  }
  return tgamma(x);
}

/* Math's one-argument functions (Math.sqrt(x), log2, ...), by name: x is an Integer or a Float, as CRuby's Float(); a
 * value outside the function's domain is Math::DomainError. */
void mrbbc_math1(MV *dst, const MV *recv, const char *name, const MV *arg) {
  static const struct { const char *name; double (*fn)(double); double lo, hi; } fns[] = {
      {"sqrt", sqrt, 0, INFINITY},   {"cbrt", cbrt, -INFINITY, INFINITY}, {"exp", exp, -INFINITY, INFINITY},
      {"log", log, 0, INFINITY},     {"log2", log2, 0, INFINITY},         {"log10", log10, 0, INFINITY},
      {"sin", rt_sin, -INFINITY, INFINITY}, {"cos", rt_cos, -INFINITY, INFINITY}, {"tan", tan, -INFINITY, INFINITY},
      {"asin", asin, -1, 1},         {"acos", acos, -1, 1},               {"atan", atan, -INFINITY, INFINITY},
      {"sinh", sinh, -INFINITY, INFINITY}, {"cosh", cosh, -INFINITY, INFINITY}, {"tanh", tanh, -INFINITY, INFINITY},
      {"asinh", asinh, -INFINITY, INFINITY}, {"acosh", acosh, 1, INFINITY}, {"atanh", atanh, -1, 1},
      {"erf", erf, -INFINITY, INFINITY},     {"erfc", erfc, -INFINITY, INFINITY}, {"gamma", math_gamma, -HUGE_VAL, INFINITY},
      {"log1p", log1p, -1, INFINITY},        {"expm1", expm1, -INFINITY, INFINITY}};
  size_t i;
  double x;
  char msg[160];
  if (!sys_is(recv, "Math")) {
    if (int_sqrt(dst, recv, name, arg)) return;
    if (tag_of(recv) == MRBBC_OBJ) no_method(name, recv);
    snprintf(msg, sizeof msg, "%s of this receiver is not lowered yet", name);
    mrbbc_raise("NotImplementedError", msg);
  }
  if (tag_of(arg) == MRBBC_FLT) x = flt_of(arg);
  else if (tag_of(arg) == MRBBC_INT) x = (double)int_of(arg);
  else if (tag_of(arg) == MRBBC_BIG) x = big_double_mv(arg);
  else {
    snprintf(msg, sizeof msg, "can't convert %s into Float", tag_of(arg) == MRBBC_NIL ? "nil" : type_text(arg));
    mrbbc_raise("TypeError", msg);
  }
  if (strcmp(name, "frexp") == 0 || strcmp(name, "lgamma") == 0) {
    /* a pair: the fraction and the exponent; log(|gamma(x)|) and gamma's sign */
    MV roots[2];
    MrbbcGCFrame frame;
    int part = 1;
    const int gamma = name[0] == 'l';
    double r;
    if (gamma && isinf(x) && x < 0) mrbbc_raise("Math::DomainError", "Numerical argument is out of domain - lgamma");
    if (!gamma) r = frexp(x, &part);
    else if (x == 0.0) { r = INFINITY; part = signbit(x) ? -1 : 1; }
    else {
      r = lgamma(x);
      /* gamma is negative between -1 and 0, -3 and -2, and so on */
      if (x < 0 && x != floor(x) && fmod(floor(x), 2.0) != 0) part = -1;
    }
    mrbbc_gc_enter(&frame, roots, 2);
    roots[0] = nil_value();
    roots[1] = nil_value();
    mv_fstore(&roots[0], new_ary_value(2));
    mv_fstore(&roots[1], flt_value(r));
    mrbbc_ary_push(&roots[0], &roots[1]);
    mv_fstore(&roots[1], int_value(part));
    mrbbc_ary_push(&roots[0], &roots[1]);
    mv_fstore(dst, roots[0]);
    mrbbc_gc_leave(&frame);
    return;
  }
  for (i = 0; i < sizeof fns / sizeof fns[0]; i++) {
    if (fns[i].name[0] != name[0] || strcmp(fns[i].name, name) != 0) continue; /* (the first byte tells most apart) */
    if (x < fns[i].lo || x > fns[i].hi) {
      snprintf(msg, sizeof msg, "Numerical argument is out of domain - %s", name);
      mrbbc_raise("Math::DomainError", msg);
    }
    {
      double r = fns[i].fn(x);
      /* glibc's cbrt is not correctly rounded: CRuby refines it with a Newton step there (math.c), as this does */
      if (fns[i].fn == cbrt && isfinite(r) && r != 0.0) r = (2.0 * r + (x / r / r)) / 3.0;
      mv_fstore(dst, flt_value(r));
    }
    return;
  }
  snprintf(msg, sizeof msg, "Math.%s is not lowered yet", name);
  mrbbc_raise("NotImplementedError", msg);
}

static double math_float_arg(const MV *v) {
  char msg[160];
  if (tag_of(v) == MRBBC_FLT) return flt_of(v);
  if (tag_of(v) == MRBBC_INT) return (double)int_of(v);
  if (tag_of(v) == MRBBC_BIG) return big_double_mv(v);
  snprintf(msg, sizeof msg, "can't convert %s into Float", tag_of(v) == MRBBC_NIL ? "nil" : type_text(v));
  mrbbc_raise("TypeError", msg);
  return 0;
}

/* Math.atan2(y, x) and Math.hypot(x, y) */
void mrbbc_math2(MV *dst, const MV *recv, const char *name, const MV *a, const MV *b) {
  char msg[160];
  double x, y;
  if (!sys_is(recv, "Math")) {
    if (tag_of(recv) == MRBBC_OBJ) no_method(name, recv);
    snprintf(msg, sizeof msg, "%s of this receiver is not lowered yet", name);
    mrbbc_raise("NotImplementedError", msg);
  }
  x = math_float_arg(a);
  y = math_float_arg(b);
  mv_fstore(dst, flt_value(strcmp(name, "atan2") == 0 ? atan2(x, y) : hypot(x, y)));
}
