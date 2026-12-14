/* mrbrt_gem_complex.c: the builtins of mruby-complex (Complex), a part of the runtime (mrbrt_internal.h). mrbrt.c
 * #includes it; with -DMRBBC_SEPARATE_GEMS=1 it is an object of its own, which a build without the gem leaves out. */
#include "mrbrt_internal.h"

/* ---- Complex ----
 * A Complex is an object of tag MRBBC_CPX holding its real and imaginary parts (Integers or Floats; a Rational part is not
 * lowered). The arithmetic follows CRuby's complex.c, so a Float result has CRuby's bits: f_add's exact-zero shortcuts
 * (0 + y is y, x + 0 is x), comp_mul's safe_mul (a zero part times an infinite one is a signed zero, not NaN), f_divide's
 * scaled quotient, and Complex.polar's special angles (0, PI/2, PI and PI/2 + PI). Integer-only division gives Integers when it is
 * exact (CRuby's Rational canonicalized) and NotImplementedError when the quotient is a Rational. */
static MCpx *cpx_of(const MV *v) { return (MCpx *)ptr_of(v); }
static int is_real(const MV *v) { int t = tag_of(v); return t == MRBBC_INT || t == MRBBC_FLT || t == MRBBC_BIG; }
/* f_zero_p: an Integer 0 or a Float zero (either sign) */
static int r_zero(const MV *v) {
  return (tag_of(v) == MRBBC_INT && int_of(v) == 0) || (tag_of(v) == MRBBC_FLT && flt_of(v) == 0.0);
}
static int r_exact_zero(const MV *v) { return tag_of(v) == MRBBC_INT && int_of(v) == 0; }

static MV cpx_new(MV re, MV im) {
  int mark = gc_protect(&re);
  MCpx *c;
  gc_protect(&im);
  c = gc_alloc(GC_CPX, sizeof *c);
  mv_store_counted(&c->re, re);
  mv_store_counted(&c->im, im);
  HDR(c)->frozen = 1;
  gc_unprotect(mark);
  return ptr_value(MRBBC_CPX, c);
}

/* the parts of a numeric value: a real one is itself and an Integer 0 */
static void cpx_parts(const MV *v, MV *re, MV *im) {
  if (tag_of(v) == MRBBC_CPX) {
    mv_store_counted(re, cpx_of(v)->re);
    mv_store_counted(im, cpx_of(v)->im);
  } else {
    mv_store_counted(re, *v);
    mv_store_counted(im, int_value(0));
  }
}

/* complex.c's f_add, f_sub and f_mul on real parts */
static void r_add(MV *dst, const MV *x, const MV *y) {
  if (r_exact_zero(x)) { mv_store_counted(dst, *y); return; }
  if ((tag_of(x) == MRBBC_INT || tag_of(x) == MRBBC_FLT) && r_exact_zero(y)) { mv_store_counted(dst, *x); return; }
  mrbbc_binop(MRBBC_OP_ADD, dst, x, y);
}
static void r_sub(MV *dst, const MV *x, const MV *y) {
  if (r_exact_zero(y)) { mv_store_counted(dst, *x); return; }
  mrbbc_binop(MRBBC_OP_SUB, dst, x, y);
}
static void r_mul(MV *dst, const MV *x, const MV *y) { mrbbc_binop(MRBBC_OP_MUL, dst, x, y); }
/* safe_mul: a non-zero Float times a zero is its sign times the zero (so Infinity * 0 is a signed zero, not NaN) */
static void r_safe_mul(MV *dst, const MV *a, const MV *b) {
  int az = r_zero(a), bz = r_zero(b);
  if (!az && bz && tag_of(a) == MRBBC_FLT && !isnan(flt_of(a))) {
    mv_store_counted(dst, flt_value((signbit(flt_of(a)) ? -1.0 : 1.0) * num_double(b)));
    return;
  }
  if (!bz && az && tag_of(b) == MRBBC_FLT && !isnan(flt_of(b))) {
    mv_store_counted(dst, flt_value(num_double(a) * (signbit(flt_of(b)) ? -1.0 : 1.0)));
    return;
  }
  r_mul(dst, a, b);
}
/* x.quo(y): a Float quotient when either is a Float; of two Integers, the Integer quotient when it is exact (a Rational
 * otherwise, which is not lowered, unless inexact is set: the Float division then, for a step of a Float result) */
static void r_quo(MV *dst, const MV *x, const MV *y, int inexact) {
  if (tag_of(x) == MRBBC_FLT || tag_of(y) == MRBBC_FLT) {
    mv_store_counted(dst, flt_value(num_double(x) / num_double(y)));
    return;
  }
  if (tag_of(x) == MRBBC_INT && tag_of(y) == MRBBC_INT) {
    if (int_of(y) == 0) mrbbc_raise("ZeroDivisionError", "divided by 0");
    if (int_of(y) == -1 || int_of(x) % int_of(y) == 0) {
      mrbbc_binop(MRBBC_OP_DIV, dst, x, y);
      return;
    }
  }
  if (inexact) {
    mv_store_counted(dst, flt_value(num_double(x) / num_double(y)));
    return;
  }
  mrbbc_raise("NotImplementedError", "a Rational part of a Complex is not lowered yet");
}
static void r_neg(MV *dst, const MV *x) { mrbbc_send0(dst, x, MRBBC_M_UMINUS); }
static void r_abs(MV *dst, const MV *x) { mrbbc_send0(dst, x, MRBBC_M_ABS); }
/* f_tpositive_p: not negative (a NaN is positive, -0.0 is not) */
static int r_tpositive(const MV *v) {
  if (tag_of(v) == MRBBC_FLT) return isnan(flt_of(v)) || !signbit(flt_of(v));
  if (tag_of(v) == MRBBC_BIG) return big_double_mv(v) > 0;
  return int_of(v) >= 0;
}
/* the comparison of two reals: -1, 0, 1, or 2 when they are unordered (a NaN) */
static int r_cmp(const MV *x, const MV *y) {
  double a, b;
  if (tag_of(x) == MRBBC_INT && tag_of(y) == MRBBC_INT) return int_of(x) < int_of(y) ? -1 : int_of(x) > int_of(y);
  if ((tag_of(x) == MRBBC_BIG || tag_of(x) == MRBBC_INT) && (tag_of(y) == MRBBC_BIG || tag_of(y) == MRBBC_INT)) {
    int c = big_cmp_mv(x, y);
    return c < 0 ? -1 : c > 0;
  }
  a = num_double(x);
  b = num_double(y);
  if (isnan(a) || isnan(b)) return 2;
  return a < b ? -1 : a > b;
}

static void real_check(const MV *v) {
  if (!is_real(v)) mrbbc_raise("TypeError", "not a real");
}

/* f_complex_polar_real: abs and arg are reals */
static void cpx_polar(MV *dst, const MV *abs, const MV *arg) {
  MV r[3];
  MrbbcGCFrame frame;
  mrbbc_gc_enter(&frame, r, 3);
  mv_store_counted(&r[0], *abs);
  mv_store_counted(&r[1], *arg);
  if (r_zero(&r[0]) || r_zero(&r[1])) {
    mv_store_counted(&r[2], flt_value(0.0));
    mv_store_counted(dst, cpx_new(r[0], r[2]));
  } else if (tag_of(&r[1]) == MRBBC_FLT) {
    const double a = flt_of(&r[1]);
    if (a == M_PI) {
      r_neg(&r[1], &r[0]);
      mv_store_counted(&r[2], flt_value(0.0));
      mv_store_counted(dst, cpx_new(r[1], r[2]));
    } else if (a == M_PI_2) {
      mv_store_counted(&r[2], flt_value(0.0));
      mv_store_counted(dst, cpx_new(r[2], r[0]));
    } else if (a == M_PI_2 + M_PI) {
      r_neg(&r[1], &r[0]);
      mv_store_counted(&r[2], flt_value(0.0));
      mv_store_counted(dst, cpx_new(r[2], r[1]));
    } else if (tag_of(&r[0]) == MRBBC_FLT) {
      const double m = flt_of(&r[0]), re = m * rt_cos(a), im = m * rt_sin(a);
      mv_store_counted(&r[1], flt_value(re));
      mv_store_counted(&r[2], flt_value(im));
      mv_store_counted(dst, cpx_new(r[1], r[2]));
    } else {
      const double ax = rt_sin(a), ay = rt_cos(a);
      mv_store_counted(&r[2], flt_value(ax));
      r_mul(&r[2], &r[0], &r[2]);
      mv_store_counted(&r[1], flt_value(ay));
      r_mul(&r[1], &r[0], &r[1]);
      mv_store_counted(dst, cpx_new(r[1], r[2]));
    }
  } else {
    /* an Integer angle: abs * cos(arg) and abs * sin(arg) of the Float functions */
    const double a = num_double(&r[1]);
    mv_store_counted(&r[1], flt_value(rt_cos(a)));
    r_mul(&r[1], &r[0], &r[1]);
    mv_store_counted(&r[2], flt_value(rt_sin(a)));
    r_mul(&r[2], &r[0], &r[2]);
    mv_store_counted(dst, cpx_new(r[1], r[2]));
  }
  mrbbc_gc_leave(&frame);
}

/* a / b of two Complex values given by their parts (f_divide with quo) */
static void cpx_divide(MV *dst, const MV *ar, const MV *ai, const MV *br, const MV *bi) {
  MV r[10];
  MrbbcGCFrame frame;
  int flo = tag_of(ar) == MRBBC_FLT || tag_of(ai) == MRBBC_FLT || tag_of(br) == MRBBC_FLT || tag_of(bi) == MRBBC_FLT;
  mrbbc_gc_enter(&frame, r, 10);
  mv_store_counted(&r[0], *ar); mv_store_counted(&r[1], *ai); mv_store_counted(&r[2], *br); mv_store_counted(&r[3], *bi);
  if (!flo) {
    /* Integers: ((ac + bd) + (bc - ad)i) / (c*c + d*d), exact or not lowered (CRuby's Rational parts) */
    int64_t a, b, c, d, ac, bd, bc, ad, cc, dd, n, x, y;
    if (tag_of(&r[0]) != MRBBC_INT || tag_of(&r[1]) != MRBBC_INT || tag_of(&r[2]) != MRBBC_INT || tag_of(&r[3]) != MRBBC_INT)
      mrbbc_raise("NotImplementedError", "Complex division of Bignum parts is not lowered yet");
    a = int_of(&r[0]); b = int_of(&r[1]); c = int_of(&r[2]); d = int_of(&r[3]);
    if (c == 0 && d == 0) mrbbc_raise("ZeroDivisionError", "divided by 0");
    if (__builtin_mul_overflow(a, c, &ac) || __builtin_mul_overflow(b, d, &bd) || __builtin_mul_overflow(b, c, &bc) ||
        __builtin_mul_overflow(a, d, &ad) || __builtin_mul_overflow(c, c, &cc) || __builtin_mul_overflow(d, d, &dd) ||
        __builtin_add_overflow(cc, dd, &n) || __builtin_add_overflow(ac, bd, &x) || __builtin_sub_overflow(bc, ad, &y))
      mrbbc_raise("NotImplementedError", "Complex division past 64 bits is not lowered yet");
    if (x % n != 0 || y % n != 0) mrbbc_raise("NotImplementedError", "a Rational part of a Complex is not lowered yet");
    mv_store_counted(&r[4], int_value(x / n));
    mv_store_counted(&r[5], int_value(y / n));
    mv_store_counted(dst, cpx_new(r[4], r[5]));
    mrbbc_gc_leave(&frame);
    return;
  }
  r_abs(&r[4], &r[2]);
  r_abs(&r[5], &r[3]);
  mv_store_counted(&r[9], int_value(1));
  if (r_cmp(&r[4], &r[5]) == 1) {
    /* r = bi / br; n = br * (1 + r*r); x = (ar + ai*r) / n; y = (ai - ar*r) / n */
    r_quo(&r[4], &r[3], &r[2], 1);
    r_mul(&r[5], &r[4], &r[4]);
    r_add(&r[5], &r[9], &r[5]);
    r_mul(&r[5], &r[2], &r[5]);
    r_mul(&r[6], &r[1], &r[4]);
    r_add(&r[6], &r[0], &r[6]);
    r_quo(&r[7], &r[6], &r[5], 1);
    r_mul(&r[6], &r[0], &r[4]);
    r_sub(&r[6], &r[1], &r[6]);
    r_quo(&r[8], &r[6], &r[5], 1);
  } else {
    /* r = br / bi; n = bi * (1 + r*r); x = (ar*r + ai) / n; y = (ai*r - ar) / n */
    r_quo(&r[4], &r[2], &r[3], 1);
    r_mul(&r[5], &r[4], &r[4]);
    r_add(&r[5], &r[9], &r[5]);
    r_mul(&r[5], &r[3], &r[5]);
    r_mul(&r[6], &r[0], &r[4]);
    r_add(&r[6], &r[6], &r[1]);
    r_quo(&r[7], &r[6], &r[5], 1);
    r_mul(&r[6], &r[1], &r[4]);
    r_sub(&r[6], &r[6], &r[0]);
    r_quo(&r[8], &r[6], &r[5], 1);
  }
  mv_store_counted(dst, cpx_new(r[7], r[8]));
  mrbbc_gc_leave(&frame);
}

/* Complex == other (nucomp_eqeq_p), with one Complex operand */
RT_SHARED int cpx_eq(const MV *a, const MV *b) {
  const MV *c = tag_of(a) == MRBBC_CPX ? a : b, *o = c == a ? b : a;
  if (tag_of(o) == MRBBC_CPX) return value_eq(&cpx_of(c)->re, &cpx_of(o)->re) && value_eq(&cpx_of(c)->im, &cpx_of(o)->im);
  if (is_real(o)) return value_eq(&cpx_of(c)->re, o) && r_zero(&cpx_of(c)->im);
  return 0;
}

/* the binary operators with a Complex operand (the other an Integer, a Float or a Complex; mrbbc_binop) */
RT_SHARED void cpx_binop(int op, MV *dst, const MV *a, const MV *b) {
  MV r[8];
  MrbbcGCFrame frame;
  const MV *c = tag_of(a) == MRBBC_CPX ? a : b;
  int ac = tag_of(a) == MRBBC_CPX, bc = tag_of(b) == MRBBC_CPX;
  if (op == MRBBC_OP_EQ || op == MRBBC_OP_NEQ) {
    int eq = cpx_eq(a, b);
    *dst = bool_value(op == MRBBC_OP_EQ ? eq : !eq);
    return;
  }
  if (op == MRBBC_OP_CMP) {
    /* nucomp_cmp: only between values whose imaginary parts are zero; nil otherwise */
    int k;
    if ((!is_real(a) && !ac) || (!is_real(b) && !bc) || (ac && !r_zero(&cpx_of(a)->im)) || (bc && !r_zero(&cpx_of(b)->im))) {
      mv_store_counted(dst, nil_value());
      return;
    }
    k = r_cmp(ac ? &cpx_of(a)->re : a, bc ? &cpx_of(b)->re : b);
    *dst = k == 2 ? nil_value() : int_value(k);
    return;
  }
  if (op != MRBBC_OP_ADD && op != MRBBC_OP_SUB && op != MRBBC_OP_MUL && op != MRBBC_OP_DIV) {
    if (op == MRBBC_OP_POW) mrbbc_raise("NotImplementedError", "Complex#** is not lowered yet");
    no_method(op_method(op), c);
  }
  if (!ac || !bc) {
    const MV *o = ac ? b : a;
    if (!is_real(o)) {
      char msg[160];
      snprintf(msg, sizeof msg, "%s can't be coerced into Complex", type_text(o));
      mrbbc_raise("TypeError", msg);
    }
  }
  mrbbc_gc_enter(&frame, r, 8);
  cpx_parts(a, &r[0], &r[1]);
  cpx_parts(b, &r[2], &r[3]);
  switch (op) {
    case MRBBC_OP_ADD:
      /* Complex + real is (re + x, im); real + Complex is the same sum (Integer#+ and Float#+ of a Complex) */
      if (ac && bc) { r_add(&r[4], &r[0], &r[2]); r_add(&r[5], &r[1], &r[3]); }
      else if (ac) { r_add(&r[4], &r[0], &r[2]); mv_store_counted(&r[5], r[1]); }
      else { r_add(&r[4], &r[2], &r[0]); mv_store_counted(&r[5], r[3]); }
      break;
    case MRBBC_OP_SUB:
      /* real - Complex is Complex(real, 0) - Complex (the coerced subtraction) */
      if (ac && !bc) { r_sub(&r[4], &r[0], &r[2]); mv_store_counted(&r[5], r[1]); }
      else { r_sub(&r[4], &r[0], &r[2]); r_sub(&r[5], &r[1], &r[3]); }
      break;
    case MRBBC_OP_MUL:
      if (ac && bc) {
        /* comp_mul */
        r_safe_mul(&r[6], &r[0], &r[2]);
        r_safe_mul(&r[7], &r[1], &r[3]);
        r_sub(&r[4], &r[6], &r[7]);
        r_safe_mul(&r[6], &r[0], &r[3]);
        r_safe_mul(&r[7], &r[1], &r[2]);
        r_add(&r[5], &r[6], &r[7]);
      } else if (ac) {
        r_mul(&r[4], &r[0], &r[2]);
        r_mul(&r[5], &r[1], &r[2]);
      } else {
        r_mul(&r[4], &r[2], &r[0]);
        r_mul(&r[5], &r[3], &r[0]);
      }
      break;
    default: /* MRBBC_OP_DIV */
      if (ac && !bc) {
        r_quo(&r[4], &r[0], &r[2], 0);
        r_quo(&r[5], &r[1], &r[2], 0);
      } else {
        cpx_divide(&r[6], &r[0], &r[1], &r[2], &r[3]);
        mv_store_counted(dst, r[6]);
        mrbbc_gc_leave(&frame);
        return;
      }
      break;
  }
  mv_store_counted(dst, cpx_new(r[4], r[5]));
  mrbbc_gc_leave(&frame);
}

/* f_format: the real part, the sign of the imaginary part, its magnitude ("*" after a non-digit) and "i" */
RT_SHARED void cpx_format(Buf *b, const MV *v) {
  const MV *re = &cpx_of(v)->re, *im = &cpx_of(v)->im;
  char h[96];
  char last;
  inspect_value(b, re);
  buf_char(b, r_tpositive(im) ? '+' : '-');
  if (tag_of(im) == MRBBC_FLT) {
    flo_format(h, fabs(flt_of(im)));
    buf_str(b, h);
    last = h[strlen(h) - 1];
  } else if (tag_of(im) == MRBBC_BIG) {
    char *s = big_text_of(im);
    buf_str(b, s[0] == '-' ? s + 1 : s);
    free(s);
    last = '0';
  } else {
    snprintf(h, sizeof h, "%llu", (unsigned long long)(int_of(im) < 0 ? -(uint64_t)int_of(im) : (uint64_t)int_of(im)));
    buf_str(b, h);
    last = '0';
  }
  if (!(last >= '0' && last <= '9')) buf_char(b, '*');
  buf_char(b, 'i');
}

/* Math.atan2(y, x) as CRuby's (the signed zeros first) */
static double ruby_atan2(double y, double x) {
  if (x == 0.0 && y == 0.0) {
    if (!signbit(x)) return y;
    if (!signbit(y)) return M_PI;
    return -M_PI;
  }
  return rt_atan2(y, x);
}

/* Complex#abs */
static void cpx_abs(MV *dst, const MV *v) {
  MV r[3];
  MrbbcGCFrame frame;
  mrbbc_gc_enter(&frame, r, 3);
  mv_store_counted(&r[0], cpx_of(v)->re);
  mv_store_counted(&r[1], cpx_of(v)->im);
  if (r_zero(&r[0])) {
    r_abs(&r[2], &r[1]);
    if (tag_of(&r[0]) == MRBBC_FLT && tag_of(&r[1]) != MRBBC_FLT) mv_store_counted(&r[2], flt_value(num_double(&r[2])));
  } else if (r_zero(&r[1])) {
    r_abs(&r[2], &r[0]);
    if (tag_of(&r[0]) != MRBBC_FLT && tag_of(&r[1]) == MRBBC_FLT) mv_store_counted(&r[2], flt_value(num_double(&r[2])));
  } else {
    mv_store_counted(&r[2], flt_value(rt_hypot(num_double(&r[0]), num_double(&r[1]))));
  }
  mv_store_counted(dst, r[2]);
  mrbbc_gc_leave(&frame);
}

/* the methods of SEND0 that a Complex answers itself; 0 for the others (class, frozen?, dup, ...: the general ones) */
RT_SHARED int cpx_send0(MV *dst, const MV *recv, int m) {
  MV r[4];
  MrbbcGCFrame frame;
  switch (m) {
    case MRBBC_M_TO_S:
    case MRBBC_M_INSPECT: {
      Buf b = BUF_INIT;
      if (m == MRBBC_M_INSPECT) buf_char(&b, '(');
      cpx_format(&b, recv);
      if (m == MRBBC_M_INSPECT) buf_char(&b, ')');
      mv_store_counted(dst, new_str_value(b.p ? b.p : "", (long)b.n));
      buf_release(&b);
      return 1;
    }
    case MRBBC_M_ABS:
      cpx_abs(dst, recv);
      return 1;
    case MRBBC_M_UPLUS:
      mv_store_counted(dst, *recv);
      return 1;
    case MRBBC_M_ZERO_P:
      mv_store_counted(dst, bool_value(r_zero(&cpx_of(recv)->re) && r_zero(&cpx_of(recv)->im)));
      return 1;
    case MRBBC_M_NONZERO_P:
      if (r_zero(&cpx_of(recv)->re) && r_zero(&cpx_of(recv)->im)) mv_store_counted(dst, nil_value());
      else mv_store_counted(dst, *recv);
      return 1;
    case MRBBC_M_TO_F:
    case MRBBC_M_TO_I:
      /* only of an exact-zero imaginary part (a Float one, even 0.0, is RangeError, as CRuby's) */
      if (!r_exact_zero(&cpx_of(recv)->im)) {
        Buf b = BUF_INIT;
        char msg[200];
        cpx_format(&b, recv);
        snprintf(msg, sizeof msg, "can't convert %.*s into %s", (int)(b.n < 150 ? b.n : 150), b.p ? b.p : "",
                 m == MRBBC_M_TO_F ? "Float" : "Integer");
        buf_release(&b);
        mrbbc_raise("RangeError", msg);
      }
      mrbbc_send0(dst, &cpx_of(recv)->re, m);
      return 1;
    case MRBBC_M_UMINUS:
    case MRBBC_M_CONJ:
      mrbbc_gc_enter(&frame, r, 4);
      mv_store_counted(&r[0], *recv);
      if (m == MRBBC_M_UMINUS) r_neg(&r[1], &cpx_of(&r[0])->re);
      else mv_store_counted(&r[1], cpx_of(&r[0])->re);
      r_neg(&r[2], &cpx_of(&r[0])->im);
      mv_store_counted(dst, cpx_new(r[1], r[2]));
      mrbbc_gc_leave(&frame);
      return 1;
    default:
      return 0;
  }
}

/* real, imaginary (imag), conjugate (conj), arg (angle, phase), abs2, rectangular (rect), polar and real? of a Complex or
 * a real Integer or Float (Numeric's: itself, 0, itself, 0 or PI, ...); polar of the Complex class is its arity error */
RT_SHARED void num_complex_send0(MV *dst, const MV *recv, int m) {
  static const char *const names[] = {"real", "imaginary", "conjugate", "arg", "abs2", "rectangular", "polar", "real?"};
  MV r[4];
  MrbbcGCFrame frame;
  int cpx = tag_of(recv) == MRBBC_CPX;
  if (m == MRBBC_M_POLAR && tag_of(recv) == MRBBC_CLS && cls_of(recv) == builtin_cls(BC_COMPLEX))
    mrbbc_raise("ArgumentError", "wrong number of arguments (given 0, expected 1..2)");
  if (!cpx && !is_real(recv)) no_method(names[m - MRBBC_M_REAL], recv);
  mrbbc_gc_enter(&frame, r, 4);
  mv_store_counted(&r[0], *recv);
  cpx_parts(&r[0], &r[1], &r[2]);
  switch (m) {
    case MRBBC_M_REAL: mv_store_counted(&r[3], r[1]); break;
    case MRBBC_M_IMAG: mv_store_counted(&r[3], r[2]); break;
    case MRBBC_M_CONJ:
      if (cpx) cpx_send0(&r[3], &r[0], MRBBC_M_CONJ);
      else mv_store_counted(&r[3], r[0]);
      break;
    case MRBBC_M_ARG:
      if (cpx) mv_store_counted(&r[3], flt_value(ruby_atan2(num_double(&r[2]), num_double(&r[1]))));
      else if (tag_of(&r[0]) == MRBBC_FLT && isnan(flt_of(&r[0]))) mv_store_counted(&r[3], r[0]);
      else if (r_tpositive(&r[0])) r[3] = int_value(0);
      else mv_store_counted(&r[3], flt_value(M_PI));
      break;
    case MRBBC_M_ABS2:
      r_mul(&r[3], &r[1], &r[1]);
      if (cpx) {
        r_mul(&r[2], &r[2], &r[2]);
        r_add(&r[3], &r[3], &r[2]);
      }
      break;
    case MRBBC_M_RECT:
    case MRBBC_M_POLAR:
      if (m == MRBBC_M_POLAR) {
        if (cpx) {
          cpx_abs(&r[1], &r[0]);
          mv_store_counted(&r[2], flt_value(ruby_atan2(num_double(&cpx_of(&r[0])->im), num_double(&cpx_of(&r[0])->re))));
        } else {
          r_abs(&r[1], &r[0]);
          num_complex_send0(&r[2], &r[0], MRBBC_M_ARG);
        }
      }
      mv_store_counted(&r[3], new_ary_value(2));
      mrbbc_ary_push(&r[3], &r[1]);
      mrbbc_ary_push(&r[3], &r[2]);
      break;
    default: /* MRBBC_M_REAL_P */
      mv_store_counted(&r[3], bool_value(!cpx));
      break;
  }
  mv_store_counted(dst, r[3]);
  mrbbc_gc_leave(&frame);
}

/* Complex.polar(abs[, arg]) and Complex.rect(real[, imag]) (and rectangular) of the Complex class (mrbbc_send_more) */
RT_SHARED void cpx_class_new(MV *dst, const MV *recv, const MV *args, long nargs, int polar) {
  MV zero = int_value(0);
  if (tag_of(recv) != MRBBC_CLS || cls_of(recv) != builtin_cls(BC_COMPLEX)) {
    if (tag_of(recv) == MRBBC_CPX) {
      char msg[96];
      snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0)", nargs);
      mrbbc_raise("ArgumentError", msg);
    }
    no_method(polar ? "polar" : "rect", recv);
  }
  if (nargs < 1 || nargs > 2) {
    char msg[96];
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1..2)", nargs);
    mrbbc_raise("ArgumentError", msg);
  }
  real_check(&args[0]);
  if (nargs == 2) real_check(&args[1]);
  if (polar) cpx_polar(dst, &args[0], nargs == 2 ? &args[1] : &zero);
  else mv_store_counted(dst, cpx_new(args[0], nargs == 2 ? args[1] : zero));
}

/* Kernel#Complex(a[, b]) (nucomp_convert) of numbers; a String is not lowered */
void mrbbc_kernel_complex(MV *dst, MV *argv, long argc) {
  MV r[5];
  MrbbcGCFrame frame;
  long i;
  if (argc < 1 || argc > 2) {
    char msg[96];
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1..2)", argc);
    mrbbc_raise("ArgumentError", msg);
  }
  for (i = 1; i <= argc; i++) {
    if (tag_of(&argv[i]) == MRBBC_NIL) mrbbc_raise("TypeError", "can't convert nil into Complex");
    if (tag_of(&argv[i]) == MRBBC_STR) mrbbc_raise("NotImplementedError", "Complex() of a String is not lowered yet");
    if (!is_real(&argv[i]) && tag_of(&argv[i]) != MRBBC_CPX) {
      char msg[160];
      snprintf(msg, sizeof msg, "can't convert %s into Complex", type_text(&argv[i]));
      mrbbc_raise("TypeError", msg);
    }
  }
  mrbbc_gc_enter(&frame, r, 5);
  mv_store_counted(&r[0], argv[1]);
  mv_store_counted(&r[1], argc == 2 ? argv[2] : int_value(0));
  /* a Complex argument of an exact-zero imaginary part is its real part */
  if (tag_of(&r[0]) == MRBBC_CPX && r_exact_zero(&cpx_of(&r[0])->im)) mv_store_counted(&r[0], cpx_of(&r[0])->re);
  if (tag_of(&r[1]) == MRBBC_CPX && r_exact_zero(&cpx_of(&r[1])->im)) mv_store_counted(&r[1], cpx_of(&r[1])->re);
  if (tag_of(&r[0]) == MRBBC_CPX && r_exact_zero(&r[1])) {
    mv_store_counted(&r[4], r[0]);
  } else if (tag_of(&r[0]) != MRBBC_CPX && tag_of(&r[1]) != MRBBC_CPX) {
    mv_store_counted(&r[4], cpx_new(r[0], r[1]));
  } else {
    /* a + b * i */
    mv_store_counted(&r[2], cpx_new(int_value(0), int_value(1)));
    mrbbc_binop(MRBBC_OP_MUL, &r[3], &r[1], &r[2]);
    mrbbc_binop(MRBBC_OP_ADD, &r[4], &r[0], &r[3]);
  }
  mv_store_counted(dst, r[4]);
  mrbbc_gc_leave(&frame);
}

