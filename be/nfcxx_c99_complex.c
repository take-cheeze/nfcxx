/* The complex arithmetic of EDG's runtime (lib_src/c99_complex.c) whose results have to be gcc's. Built by the host C compiler,
   not by eccp: eccp lowers `_Complex` to the calls defined here. scripts/edg-complex.sh puts it in libC.a.

   - multiply and divide follow C99 Annex G for infinities, zeros and NaNs, through the compiler's own `_Complex` operators;
   - an operation with one real operand works on each part, as gcc does, instead of converting the real one to complex first
     (be/nfcxx_complex_lower.h calls these). */

#if defined(__aarch64__) && !defined(__SIZEOF_FLOAT128__)
typedef long double __float128; /* the IEEE quad */
#define __SIZEOF_FLOAT128__ 16
#endif

/* NAME: the name in the symbols; T: the type of the parts; W: the type a product or quotient of two complex values is computed in */
#define COMPLEX_OPS(NAME, T, W)                                                                                              \
  typedef struct { T v[2]; } NAME##_t;                                                                                       \
  static __complex__ W NAME##_in(NAME##_t z) {                                                                               \
    __complex__ W x;                                                                                                         \
    __real__ x = z.v[0];                                                                                                     \
    __imag__ x = z.v[1];                                                                                                     \
    return x;                                                                                                                \
  }                                                                                                                          \
  static NAME##_t NAME##_out(T re, T im) {                                                                                   \
    NAME##_t r;                                                                                                              \
    r.v[0] = re;                                                                                                             \
    r.v[1] = im;                                                                                                             \
    return r;                                                                                                                \
  }                                                                                                                          \
  NAME##_t __c99_complex_##NAME##_multiply(NAME##_t a, NAME##_t b) {                                                         \
    __complex__ W x = NAME##_in(a) * NAME##_in(b);                                                                           \
    return NAME##_out((T)__real__ x, (T)__imag__ x);                                                                         \
  }                                                                                                                          \
  NAME##_t __c99_complex_##NAME##_divide(NAME##_t a, NAME##_t b) {                                                           \
    __complex__ W x = NAME##_in(a) / NAME##_in(b);                                                                           \
    return NAME##_out((T)__real__ x, (T)__imag__ x);                                                                         \
  }                                                                                                                          \
  NAME##_t __nfcxx_complex_##NAME##_mul_r(NAME##_t a, T r) { return NAME##_out(a.v[0] * r, a.v[1] * r); }                    \
  NAME##_t __nfcxx_complex_##NAME##_r_mul(T r, NAME##_t a) { return NAME##_out(r * a.v[0], r * a.v[1]); }                    \
  NAME##_t __nfcxx_complex_##NAME##_div_r(NAME##_t a, T r) { return NAME##_out(a.v[0] / r, a.v[1] / r); }                    \
  NAME##_t __nfcxx_complex_##NAME##_add_r(NAME##_t a, T r) { return NAME##_out(a.v[0] + r, a.v[1]); }                        \
  NAME##_t __nfcxx_complex_##NAME##_r_add(T r, NAME##_t a) { return NAME##_out(r + a.v[0], a.v[1]); }                        \
  NAME##_t __nfcxx_complex_##NAME##_sub_r(NAME##_t a, T r) { return NAME##_out(a.v[0] - r, a.v[1]); }                        \
  NAME##_t __nfcxx_complex_##NAME##_r_sub(T r, NAME##_t a) { return NAME##_out(r - a.v[0], -a.v[1]); }

COMPLEX_OPS(float, float, float)
COMPLEX_OPS(double, double, double)
COMPLEX_OPS(long_double, long double, long double)
#ifdef __FLT16_MANT_DIG__
COMPLEX_OPS(float16, _Float16, float)
#endif
#ifdef __BFLT16_MANT_DIG__
COMPLEX_OPS(bfloat16, __typeof__(0.0bf16), float)
#endif
#ifdef __SIZEOF_FLOAT80__
COMPLEX_OPS(float80, __float80, long double)
#endif
#ifdef __SIZEOF_FLOAT128__
#ifdef __clang__
COMPLEX_OPS(float128, __float128, __float128)
#else
COMPLEX_OPS(float128, __float128, _Float128) /* gcc C has no __complex__ __float128 */
#endif
#endif
