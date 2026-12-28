// <amp_math.h>: fast_math and precise_math. amp.h has the common functions (float, the same in both namespaces); this adds
// the rest, built from those and from the float's bits, and the double overloads of precise_math. erf and erfc are approximations, good to a few
// millionths. Missing: lgamma, tgamma, erfinv, erfcinv and remquo.
#ifndef NFCXX_AMP_MATH_H
#define NFCXX_AMP_MATH_H

#include <amp.h>
#ifdef __GNUC__
#pragma GCC system_header
#endif

namespace Concurrency {
namespace details {
union float_bits { float f; unsigned u; };
inline unsigned to_bits(float x) { float_bits b; b.f = x; return b.u; }
inline float from_bits(unsigned u) { float_bits b; b.u = u; return b.f; }
// 2^n for n in [-126, 127]
inline float pow2i(int n) { return from_bits((unsigned)(n + 127) << 23); }
// Vulkan has no expm1, log1p or erf. The rounding error of exp(x) - 1 and 1 + x cancels against that of their logarithm.
inline float expm1_(float x) {
  const float u = sycl::exp(x);
  if (u == 1.0f) return x;
  if (u - 1.0f == -1.0f) return -1.0f;
  const float l = sycl::log(u);
  return u == l ? u : (u - 1.0f) * (x / l);  // u == l: both are infinity
}
inline float log1p_(float x) {
  const float u = 1.0f + x;
  if (u == 1.0f) return x;
  const float l = sycl::log(u);
  return u == l ? u : l * (x / (u - 1.0f));
}
// Abramowitz and Stegun 7.1.26: erfc of x >= 0 with an absolute error below 1.5e-7
inline float erfc_positive(float x) {
  const float t = 1.0f / (1.0f + 0.3275911f * x);
  return t * (0.254829592f + t * (-0.284496736f + t * (1.421413741f + t * (-1.453152027f + t * 1.061405429f)))) *
         sycl::exp(-x * x);
}
inline float erfc_(float x) { return x < 0.0f ? 2.0f - erfc_positive(-x) : erfc_positive(x); }
inline float erf_(float x) {
  const float a = sycl::fabs(x);
  if (a < 0.5f) {  // the series, which keeps the relative accuracy near 0
    const float s = x * x;
    return x * (1.12837917f + s * (-0.376126389f + s * (0.112837917f + s * (-0.026866171f + s * 0.0052239776f))));
  }
  const float r = 1.0f - erfc_positive(a);
  return x < 0.0f ? -r : r;
}
}  // namespace details

#define NFCXX_AMP_MORE_MATH                                                                                             \
  inline int isnan(float x) { return (details::to_bits(x) & 0x7fffffffu) > 0x7f800000u; }                              \
  inline int isinf(float x) { return (details::to_bits(x) & 0x7fffffffu) == 0x7f800000u; }                             \
  inline int isfinite(float x) { return (details::to_bits(x) & 0x7f800000u) != 0x7f800000u; }                          \
  inline int signbit(float x) { return (int)(details::to_bits(x) >> 31); }                                             \
  inline float copysign(float x, float y) {                                                                            \
    return details::from_bits((details::to_bits(x) & 0x7fffffffu) | (details::to_bits(y) & 0x80000000u));              \
  }                                                                                                                    \
  inline float log10(float x) { return sycl::log2(x) * 0.30102999566f; }                                               \
  inline float exp10(float x) { return sycl::exp2(x * 3.32192809489f); }                                               \
  inline float expm1(float x) { return details::expm1_(x); }                                                          \
  inline float log1p(float x) { return details::log1p_(x); }                                                           \
  inline float erf(float x) { return details::erf_(x); }                                                               \
  inline float erfc(float x) { return details::erfc_(x); }                                                             \
  inline float fma(float x, float y, float z) { return sycl::fma(x, y, z); }                                           \
  inline float acosh(float x) { return sycl::log(x + sycl::sqrt(x - 1.0f) * sycl::sqrt(x + 1.0f)); }                   \
  inline float asinh(float x) {                                                                                        \
    const float a = sycl::fabs(x);                                                                                     \
    return copysign(details::log1p_(a + a * a / (1.0f + sycl::sqrt(a * a + 1.0f))), x);                                    \
  }                                                                                                                    \
  inline float atanh(float x) { return 0.5f * details::log1p_(2.0f * x / (1.0f - x)); }                                    \
  inline float cbrt(float x) {                                                                                         \
    if (x == 0.0f || !isfinite(x)) return x;                                                                           \
    float r = copysign(sycl::pow(sycl::fabs(x), 1.0f / 3.0f), x);                                                      \
    return r - (r - x / (r * r)) / 3.0f;                                                                               \
  }                                                                                                                    \
  inline float sinpi(float x) { return sycl::sin(3.14159265358979f * (x - 2.0f * sycl::round(x * 0.5f))); }            \
  inline float cospi(float x) { return sycl::cos(3.14159265358979f * (x - 2.0f * sycl::round(x * 0.5f))); }            \
  inline float tanpi(float x) { return sycl::tan(3.14159265358979f * (x - sycl::round(x))); }                          \
  inline float fdim(float x, float y) { return x > y ? x - y : 0.0f; }                                                 \
  inline float hypot(float x, float y) {                                                                               \
    const float a = sycl::fabs(x), b = sycl::fabs(y), m = a > b ? a : b;                                               \
    if (m == 0.0f || !isfinite(m)) return m;                                                                           \
    return m * sycl::sqrt((a / m) * (a / m) + (b / m) * (b / m));                                                      \
  }                                                                                                                    \
  inline float rint(float x) {                                                                                         \
    if (!(sycl::fabs(x) < 8388608.0f)) return x;                                                                       \
    float f = sycl::floor(x);                                                                                          \
    const float d = x - f;                                                                                             \
    if (d > 0.5f || (d == 0.5f && ((int)f & 1))) f += 1.0f;                                                            \
    return copysign(f, x);                                                                                             \
  }                                                                                                                    \
  inline float nearbyint(float x) { return rint(x); }                                                                  \
  inline float remainder(float x, float y) { return x - rint(x / y) * y; }                                             \
  inline int ilogb(float x) { return (int)((details::to_bits(x) >> 23) & 0xff) - 127; }                                \
  inline float logb(float x) { return (float)ilogb(x); }                                                               \
  inline float ldexp(float x, int n) {                                                                                 \
    n = n > 300 ? 300 : n < -300 ? -300 : n;                                                                           \
    for (; n > 127; n -= 127) x *= details::pow2i(127);                                                                \
    for (; n < -126; n += 126) x *= details::pow2i(-126);                                                              \
    return x * details::pow2i(n);                                                                                      \
  }                                                                                                                    \
  inline float scalb(float x, float n) { return ldexp(x, (int)n); }                                                    \
  /* normal numbers; a denormal comes back as it is, with exponent 0 */                                                \
  inline float frexp(float x, int *e) {                                                                                \
    const unsigned u = details::to_bits(x), ex = (u >> 23) & 0xff;                                                     \
    if (ex == 0 || ex == 0xff) { *e = 0; return x; }                                                                   \
    *e = (int)ex - 126;                                                                                                \
    return details::from_bits((u & 0x807fffffu) | 0x3f000000u);                                                        \
  }                                                                                                                    \
  inline float modf(float x, float *whole) {                                                                           \
    *whole = sycl::trunc(x);                                                                                           \
    return copysign(isinf(x) ? 0.0f : x - *whole, x);                                                                  \
  }                                                                                                                    \
  inline void sincos(float x, float *s, float *c) { *s = sycl::sin(x); *c = sycl::cos(x); }                            \
  inline float nextafter(float x, float y) {                                                                           \
    if (isnan(x) || isnan(y)) return x + y;                                                                            \
    if (x == y) return y;                                                                                              \
    if (x == 0.0f) return copysign(details::from_bits(1u), y);                                                         \
    return details::from_bits(details::to_bits(x) + ((x < y) == (x > 0.0f) ? 1 : -1));                                 \
  }

namespace fast_math { NFCXX_AMP_MORE_MATH }
namespace precise_math {
NFCXX_AMP_MORE_MATH
#define NFCXX_AMP_DOUBLE1(n) inline double n(double x) { return sycl::n(x); }
#define NFCXX_AMP_DOUBLE2(n) inline double n(double x, double y) { return sycl::n(x, y); }
NFCXX_AMP_DOUBLE1(sqrt) NFCXX_AMP_DOUBLE1(rsqrt) NFCXX_AMP_DOUBLE1(exp) NFCXX_AMP_DOUBLE1(exp2) NFCXX_AMP_DOUBLE1(log)
NFCXX_AMP_DOUBLE1(log2) NFCXX_AMP_DOUBLE1(sin) NFCXX_AMP_DOUBLE1(cos) NFCXX_AMP_DOUBLE1(tan) NFCXX_AMP_DOUBLE1(fabs)
NFCXX_AMP_DOUBLE1(floor) NFCXX_AMP_DOUBLE1(ceil) NFCXX_AMP_DOUBLE1(round) NFCXX_AMP_DOUBLE1(trunc)
NFCXX_AMP_DOUBLE2(pow) NFCXX_AMP_DOUBLE2(fmin) NFCXX_AMP_DOUBLE2(fmax)
#undef NFCXX_AMP_DOUBLE1
#undef NFCXX_AMP_DOUBLE2
}  // namespace precise_math
#undef NFCXX_AMP_MORE_MATH

}  // namespace Concurrency

#endif
