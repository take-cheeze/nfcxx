/* GCC's integer _Complex types (_Complex int, 4i) in the front end. A tk_complex type has a floating kind only; the
   integer ones are further kinds (fk_ci_*, put in il_def.h by scripts/setup-pathb.sh) that no type but a complex one has:
   float_type() of such a kind is the integer type of its parts. A constant's parts are kept as 64-bit integers in the
   bytes of the floating value. The operations are lowered by nfcxx_cint_lower.h. docs/notes/pathb-cint.md */
#ifndef NFCXX_CINT_H
#define NFCXX_CINT_H
#include "const_ints.h"
#include "error.h"
#include "float_pt.h"
#include <string.h>
BEGIN_EDG_NAMESPACE

#define NFCXX_CINT_KINDS ((int)fk_last - (int)fk_ci_first)

/* the integer kind of the parts */
static inline an_integer_kind nfcxx_cint_int(int fk) {
  static const an_integer_kind kinds[] = {ik_char, ik_signed_char, ik_unsigned_char, ik_short, ik_unsigned_short, ik_int,
                                          ik_unsigned_int, ik_long, ik_unsigned_long, ik_long_long, ik_unsigned_long_long};
  static_assert(sizeof kinds / sizeof kinds[0] == NFCXX_CINT_KINDS, "one integer kind for each fk_ci_*");
  return kinds[fk - (int)fk_ci_first];
}
/* the kind of a complex type of such integers, fk_last when there is none (__int128, _BitInt) */
static inline a_float_kind nfcxx_cint_kind(an_integer_kind ik) {
  for (int k = (int)fk_ci_first; k < (int)fk_last; k++)
    if (nfcxx_cint_int(k) == ik) return (a_float_kind)k;
  return (a_float_kind)fk_last;
}
static inline a_type_ptr nfcxx_cint_type(a_type_ptr part) {
  part = skip_typerefs(part);
  if (part->kind != (a_type_kind)tk_integer || part->variant.integer.bool_type || part->variant.integer.enum_type) return NULL;
  a_float_kind fk = nfcxx_cint_kind(part->variant.integer.int_kind);
  return fk == (a_float_kind)fk_last ? NULL : complex_type(fk);
}
static inline int nfcxx_cint_signed(int fk) { return int_kind_is_signed[(int)nfcxx_cint_int(fk)]; }
static inline a_targ_size_t nfcxx_cint_size(int fk) {
  a_targ_size_t size;
  a_targ_alignment align;
  get_integer_size_and_alignment(nfcxx_cint_int(fk), &size, &align);
  return size;
}
static inline const char *nfcxx_cint_mangled(int fk) {
  static const char *const codes[] = {"Cc", "Ca", "Ch", "Cs", "Ct", "Ci", "Cj", "Cl", "Cm", "Cx", "Cy"};
  return codes[fk - (int)fk_ci_first];
}

/* A part of a constant: 64 bits, extended from the width of the kind. */
static inline unsigned long long nfcxx_cint_wrap(int fk, unsigned long long v) {
  int bits = (int)nfcxx_cint_size(fk) * 8;
  if (bits >= 64) return v;
  v &= (1ULL << bits) - 1;
  if (nfcxx_cint_signed(fk) && (v >> (bits - 1))) v |= ~0ULL << bits;
  return v;
}
static inline unsigned long long nfcxx_cint_get(const an_internal_float_value *f) {
  unsigned long long v;
  memcpy(&v, f, sizeof v);
  return v;
}
static inline void nfcxx_cint_put(int fk, unsigned long long v, an_internal_float_value *f) {
  memset((void *)f, 0, sizeof *f);
  v = nfcxx_cint_wrap(fk, v);
  memcpy((void *)f, &v, sizeof v);
}
static inline unsigned long long nfcxx_cint_div(int fk, unsigned long long a, unsigned long long b) {
  if (!nfcxx_cint_signed(fk)) return a / b;
  return b == ~0ULL ? 0 - a : (unsigned long long)((long long)a / (long long)b);
}
static inline void nfcxx_cint_op(int fk, char op, an_internal_float_value *a, an_internal_float_value *b, an_internal_float_value *r) {
  unsigned long long x = nfcxx_cint_get(a), y = nfcxx_cint_get(b);
  nfcxx_cint_put(fk, op == '+' ? x + y : op == '-' ? x - y : x * y, r);
}
/* a / b with GCC's steps (expand_complex_div_wide), each of them in the type of the parts: the ratio is an integer too, so
   the quotient is not the nearest one. 0: a division by zero. */
static inline int nfcxx_cint_divide(int fk, an_internal_complex_value *a, an_internal_complex_value *b, an_internal_complex_value *r) {
#define NFCXX_W(e) nfcxx_cint_wrap(fk, (e))
  unsigned long long ar = nfcxx_cint_get(&a->real), ai = nfcxx_cint_get(&a->imag);
  unsigned long long br = nfcxx_cint_get(&b->real), bi = nfcxx_cint_get(&b->imag);
  int sg = nfcxx_cint_signed(fk);
  unsigned long long mr = sg && (long long)br < 0 ? NFCXX_W(0 - br) : br, mi = sg && (long long)bi < 0 ? NFCXX_W(0 - bi) : bi;
  int swap = sg ? (long long)mr < (long long)mi : mr < mi;
  unsigned long long p = swap ? br : bi, q = swap ? bi : br, x = swap ? ar : ai, y = swap ? ai : ar, ratio, div;
  if (q == 0) return 0;
  ratio = NFCXX_W(nfcxx_cint_div(fk, p, q));
  div = NFCXX_W(p * ratio + q);
  if (div == 0) return 0;
  nfcxx_cint_put(fk, nfcxx_cint_div(fk, NFCXX_W(x * ratio + y), div), &r->real);
  nfcxx_cint_put(fk, nfcxx_cint_div(fk, NFCXX_W(swap ? y * ratio - x : x - y * ratio), div), &r->imag);
  return 1;
#undef NFCXX_W
}
/* the integer constant that is one part of a complex one, and the part that is an integer constant */
static inline void nfcxx_cint_constant(int fk, an_internal_float_value *part, a_constant_ptr con) {
  unsigned long long v = nfcxx_cint_get(part);
  set_constant_kind(con, (a_constant_repr_kind)ck_integer);
  if (nfcxx_cint_signed(fk)) set_integer_value(&con->variant.integer_value, (a_host_large_integer)v);
  else set_unsigned_integer_value(&con->variant.integer_value, (a_host_large_unsigned)v);
}
static inline an_internal_float_value nfcxx_cint_part(a_constant_ptr con) {
  an_internal_float_value f;
  a_boolean err = FALSE;
  if (con->kind != (a_constant_repr_kind)ck_integer) return con->variant.float_value;
  conv_integer_value_to_float(&con->variant.integer_value, int_constant_is_signed(con), &f,
                              nfcxx_cint_kind(skip_typerefs(con->type)->variant.integer.int_kind), &err);
  return f;
}

/* the part of a complex value of type `type`, as the constant evaluation keeps an integer; 0: not an integer complex type */
static inline int nfcxx_cint_int_part(a_type_ptr type, an_internal_float_value *part, void *result) {
  type = skip_typerefs(type);
  if (type->kind != (a_type_kind)tk_complex || !is_cint_kind(type->variant.float_kind)) return 0;
  unsigned long long v = nfcxx_cint_get(part);
  if (nfcxx_cint_signed(type->variant.float_kind)) set_integer_value((an_integer_value *)result, (a_host_large_integer)v);
  else set_unsigned_integer_value((an_integer_value *)result, (a_host_large_unsigned)v);
  return 1;
}

/* the constant evaluation of `*to op= by`, computed in the kind of `by`, which has been converted to the common type */
typedef void nfcxx_cx_op(a_float_kind, an_internal_complex_value *, an_internal_complex_value *, an_internal_complex_value *, a_boolean *, a_boolean *);
static inline void nfcxx_cx_assign(nfcxx_cx_op *op, a_float_kind kind, a_float_kind in, an_internal_complex_value *to,
                                   an_internal_complex_value *by, a_boolean *err, a_boolean *mode) {
  an_internal_complex_value v = *to, w;
  if (kind != in) {
    fp_change_kind(&to->real, kind, &v.real, in, err, mode);
    if (!*err) fp_change_kind(&to->imag, kind, &v.imag, in, err, mode);
    if (*err) return;
  }
  op(in, &v, by, &w, err, mode);
  v = w;
  if (!*err && kind != in) {
    fp_change_kind(&w.real, in, &v.real, kind, err, mode);
    if (!*err) fp_change_kind(&w.imag, in, &v.imag, kind, err, mode);
  }
  if (!*err) *to = v;
}

/* The type of an operation with an operand of an integer complex type and none of a floating type; NULL: not one of them.
   GCC's c_common_type, which does not promote the parts; g++ promotes them. */
static inline a_type_ptr nfcxx_cint_common(a_type_ptr t1, a_type_ptr t2) {
  an_integer_kind k[2];
  a_type_ptr t[2] = {skip_typerefs(t1), skip_typerefs(t2)};
  int any = 0;
  for (int i = 0; i < 2; i++) {
    if (t[i]->kind == (a_type_kind)tk_complex && is_cint_kind(t[i]->variant.float_kind)) {
      any = 1;
      t[i] = integer_type(nfcxx_cint_int(t[i]->variant.float_kind));
      if (!C_mode()) t[i] = skip_typerefs(type_after_integral_promotion(t[i]));
    } else if (is_integral_or_enum_type(t[i])) {
      t[i] = skip_typerefs(type_after_integral_promotion(t[i]));
    } else {
      return NULL;
    }
    k[i] = t[i]->variant.integer.int_kind;
  }
  if (!any) return NULL;
  a_float_kind f1 = nfcxx_cint_kind(k[0]), f2 = nfcxx_cint_kind(k[1]);
  if (f1 == (a_float_kind)fk_last || f2 == (a_float_kind)fk_last) {
    pos_error(ec_complex_integral_type, &error_position);
    return error_type();
  }
  a_targ_size_t s1 = nfcxx_cint_size(f1), s2 = nfcxx_cint_size(f2);
  if (s1 != s2) return complex_type(s1 > s2 ? f1 : f2);
  /* the same width: the higher rank, unsigned when one is (the kinds are in the order of the ranks, signed first) */
  int hi = (int)f1 > (int)f2 ? (int)f1 : (int)f2;
  if (hi >= (int)fk_ci_short && nfcxx_cint_signed(hi) && !(nfcxx_cint_signed(f1) && nfcxx_cint_signed(f2))) hi++;
  return complex_type((a_float_kind)hi);
}

/* The suffix of an integer literal with one i or j in it (4i, 4ull i without the space): its length, or 0. */
static inline int nfcxx_cint_suffix(const char *p) {
  int n = 0, i = 0, u = 0, l = 0;
  for (;; n++) {
    char c = p[n];
    if (c == 'i' || c == 'I' || c == 'j' || c == 'J') i++;
    else if (c == 'u' || c == 'U') u++;
    else if ((c == 'l' || c == 'L') && l == 0) l = 1, n += p[n + 1] == c;
    else break;
  }
  if (i != 1 || u > 1) return 0;
  return (p[n] >= '0' && p[n] <= '9') || (p[n] >= 'a' && p[n] <= 'z') || (p[n] >= 'A' && p[n] <= 'Z') || p[n] == '_' ? 0 : n;
}
END_EDG_NAMESPACE
#endif
