/* mrbrt_gem_math.c: the builtins of mruby-math (Math's functions), a part of the runtime (mrbrt_internal.h). mrbrt.c
 * #includes it; with -DMRBBC_SEPARATE_GEMS=1 it is an object of its own, which a build without the gem leaves out. */
#include "mrbrt_internal.h"

/* Math's one-argument functions (Math.sqrt(x), log2, ...), by name: x is an Integer or a Float, as CRuby's Float(); a
 * value outside the function's domain is Math::DomainError. */
void mrbbc_math1(MV *dst, const MV *recv, const char *name, const MV *arg) {
  static const struct { const char *name; double (*fn)(double); double lo, hi; } fns[] = {
      {"sqrt", sqrt, 0, INFINITY},   {"cbrt", cbrt, -INFINITY, INFINITY}, {"exp", exp, -INFINITY, INFINITY},
      {"log", log, 0, INFINITY},     {"log2", log2, 0, INFINITY},         {"log10", log10, 0, INFINITY},
      {"sin", rt_sin, -INFINITY, INFINITY}, {"cos", rt_cos, -INFINITY, INFINITY}, {"tan", tan, -INFINITY, INFINITY},
      {"asin", asin, -1, 1},         {"acos", acos, -1, 1},               {"atan", atan, -INFINITY, INFINITY},
      {"sinh", sinh, -INFINITY, INFINITY}, {"cosh", cosh, -INFINITY, INFINITY}, {"tanh", tanh, -INFINITY, INFINITY}};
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
