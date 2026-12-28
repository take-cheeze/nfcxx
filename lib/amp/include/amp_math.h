// <amp_math.h>: fast_math and precise_math. amp.h has the common functions (float, the same in both namespaces); this adds
// the rest, built from those and from the float's bits, the double overloads of precise_math, and direct3d::noise.
// erf and erfc are approximations, good to a few millionths.
// Double: exp, exp2, log, log2, sin, cos, tan and pow are computed here with basic double arithmetic (the same code on the
// host and on an accelerator), and are good to about 1 ulp (log2 2, tan 2.6). The functions that only take float have no
// double overload: a double argument is converted.
#ifndef NFCXX_AMP_MATH_H
#define NFCXX_AMP_MATH_H

#include <amp.h>
#include <cmath>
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
// ------------------------------------------------------------------------------------------------ gamma, inverse erf

// lgamma(2 + t) for |t| <= 0.5: (1 - Euler's gamma) t + sum over k of (-t)^k (zeta(k) - 1) / k
inline float lgamma2_(float t) {
  return t * (0.422784335f + t * (0.322467033f + t * (-0.0673523011f + t * (0.0205808084f + t * (-0.00738555103f +
         t * (0.00289051033f + t * (-0.00119275391f + t * (0.000509669524f + t * (-0.000223154758f +
         t * (0.0000994575127f + t * (-0.0000449262367f + t * 0.0000205072127f)))))))))));
}
// log(1 + t) for -0.5 <= t <= 0.5, as 2 atanh(t / (2 + t)); Vulkan's log is only absolutely accurate near 1
inline float lg1p(float t) {
  const float s = t / (2.0f + t), z = s * s;
  return s * (2.0f + z * (0.666666667f + z * (0.4f + z * (0.285714286f + z * (0.222222222f + z * (0.181818182f +
         z * (0.153846154f + z * 0.133333333f)))))));
}
inline float lgamma_positive(float x) {
  if (x >= 8.0f) {  // Stirling
    if (x > 3.4e38f) return x;
    const float r = 1.0f / x, s = r * r;
    return (x - 0.5f) * (sycl::log(x) - 1.0f) + 0.418938533f + r * (0.0833333333f - s * (0.00277777778f - s * 0.000793650794f));
  }
  if (x < 0.5f) return lgamma2_(x) - lg1p(x) - sycl::log(x);
  if (x < 1.5f) return lgamma2_(x - 1.0f) - lg1p(x - 1.0f);
  float p = 1.0f;
  while (x > 2.5f) { x -= 1.0f; p *= x; }
  return lgamma2_(x - 2.0f) + sycl::log(p);
}
// Near a zero of lgamma between two negative integers the error is absolute, not relative.
inline float lgamma_(float x) {
  if (x != x) return x;
  if (x > 0.0f) return lgamma_positive(x);
  if (x == sycl::floor(x)) return from_bits(0x7f800000u);  // the poles, and -infinity
  if (x > -0.5f) return lgamma2_(x) - lg1p(x) - sycl::log(-x);
  const float s = sycl::sin(3.14159265f * (x - sycl::round(x)));
  return sycl::log(3.14159265f / sycl::fabs(x * s)) - lgamma_positive(-x);
}
// the recurrence down or up to [1.5, 2.5], then exp of the series
inline float tgamma_(float x) {
  if (x != x) return x;
  if (x == 0.0f) return from_bits((to_bits(x) & 0x80000000u) | 0x7f800000u);
  if (x < 0.0f && x == sycl::floor(x)) return from_bits(0x7fc00000u);
  if (x > 35.1f) return from_bits(0x7f800000u);
  if (x < -43.0f) return ((int)sycl::fmod(sycl::floor(x), 2.0f)) ? -0.0f : 0.0f;
  float r = 1.0f;
  if (x > 2.5f) {
    while (x > 2.5f) { x -= 1.0f; r *= x; }
  } else {
    while (x < 1.5f) { r /= x; x += 1.0f; }
  }
  return r * sycl::exp(lgamma2_(x - 2.0f));
}
// M. Giles, "Approximating the erfinv function", single precision: erfinv(x) / x as a function of w = -log(1 - x^2)
inline float erfinv_ratio(float w) {
  float p;
  if (w < 5.0f) {
    w -= 2.5f;
    p = 2.81022636e-08f;
    p = 3.43273939e-07f + p * w;
    p = -3.5233877e-06f + p * w;
    p = -4.39150654e-06f + p * w;
    p = 0.00021858087f + p * w;
    p = -0.00125372503f + p * w;
    p = -0.00417768164f + p * w;
    p = 0.246640727f + p * w;
    p = 1.50140941f + p * w;
  } else {
    w = sycl::sqrt(w) - 3.0f;
    p = -0.000200214257f;
    p = 0.000100950558f + p * w;
    p = 0.00134934322f + p * w;
    p = -0.00367342844f + p * w;
    p = 0.00573950773f + p * w;
    p = -0.0076224613f + p * w;
    p = 0.00943887047f + p * w;
    p = 1.00167406f + p * w;
    p = 2.83297682f + p * w;
  }
  return p;
}
inline float erfinv_(float x) {
  const float a = sycl::fabs(x);
  if (!(a < 1.0f)) return a == 1.0f ? from_bits((to_bits(x) & 0x80000000u) | 0x7f800000u) : from_bits(0x7fc00000u);
  return x * erfinv_ratio(-sycl::log((1.0f - a) * (1.0f + a)));
}
inline float erfcinv_(float y) {
  if (!(y > 0.0f && y < 2.0f))
    return y == 0.0f ? from_bits(0x7f800000u) : y == 2.0f ? from_bits(0xff800000u) : from_bits(0x7fc00000u);
  if (y < 1e-5f) {  // z^2 = -log(y sqrt(pi) d(z)), d the continued fraction z + (1/2)/(z + (2/2)/(z + (3/2)/(z + ...)))
    const float l = sycl::log(y);
    float z = sycl::sqrt(-l);
    for (int k = 0; k < 6; k++) {
      float d = z;
      for (int i = 12; i > 0; i--) d = z + 0.5f * (float)i / d;
      z = sycl::sqrt(-l - sycl::log(d * 1.77245385f));
    }
    return z;
  }
  return (1.0f - y) * erfinv_ratio(-sycl::log(y * (2.0f - y)));
}
// x - n y, n the integer nearest x / y (even on a tie), computed exactly by shifting and subtracting; *quo gets the low
// 31 bits of |n| with the sign of x / y
inline float remquo_(float x, float y, int *quo) {
  const unsigned ux = to_bits(x), uy = to_bits(y);
  float a = from_bits(ux & 0x7fffffffu);
  const float b = from_bits(uy & 0x7fffffffu);
  *quo = 0;
  if (!(a < from_bits(0x7f800000u)) || !(b > 0.0f)) return from_bits(0x7fc00000u);
  unsigned q = 0;
  if (a >= b) {
    float t = b;
    int n = 0;
    while (t <= a * 0.5f) { t *= 2.0f; n++; }
    for (; n >= 0; n--, t *= 0.5f) {
      q <<= 1;
      if (a >= t) { a -= t; q |= 1u; }
    }
  }
  if (a > b - a || (a == b - a && (q & 1u))) { a -= b; q++; }
  const int m = (int)(q & 0x7fffffffu);
  *quo = (ux ^ uy) >> 31 ? -m : m;
  return (ux >> 31) ? -a : a;
}
// 1-D gradient noise: a hashed slope in [-1, 1] at each integer, blended with a quintic
inline float noise_slope(int i) {
  unsigned h = (unsigned)i * 0x9e3779b1u + 0x7f4a7c15u;
  h = (h ^ (h >> 16)) * 0x85ebca6bu;
  h = (h ^ (h >> 13)) * 0xc2b2ae35u;
  h ^= h >> 16;
  return (float)(h >> 8) * (2.0f / 16777215.0f) - 1.0f;
}
inline float noise_(float x) {
  if (!(sycl::fabs(x) < 8388608.0f)) return 0.0f;
  const float i = sycl::floor(x), f = x - i;
  const float a = noise_slope((int)i) * f, b = noise_slope((int)i + 1) * (f - 1.0f);
  const float t = f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f);
  return 2.0f * (a + t * (b - a));
}

// ------------------------------------------------------------------------------------------------ double
// Only + - * /, comparisons, conversions and the bits: the SYCL layer has no double builtins on an accelerator.

union double_bits { double d; unsigned long long u; };
inline unsigned long long to_bits64(double x) { double_bits b; b.d = x; return b.u; }
inline double from_bits64(unsigned long long u) { double_bits b; b.u = u; return b.d; }
inline double dpow2i(int n) { return from_bits64((unsigned long long)(n + 1023) << 52); }  // n in [-1022, 1023]
inline double dinf() { return from_bits64(0x7ff0000000000000ULL); }
inline double dnan() { return from_bits64(0x7ff8000000000000ULL); }
inline double dabs(double x) { return from_bits64(to_bits64(x) & 0x7fffffffffffffffULL); }
// an unevaluated sum hi + lo
struct dd { double hi, lo; };
inline dd make_dd(double hi, double lo) { dd r; r.hi = hi; r.lo = lo; return r; }
// x with its last bit cleared. A Vulkan driver may simplify floating-point arithmetic algebraically ((a + b) - a to b),
// which would cancel the compensation terms below; it cannot see through the integer operation, and a sum that is off by
// its last bit is compensated like any other.
inline double blunt(double x) { return from_bits64(to_bits64(x) & ~1ULL); }
inline bool dfinite(double x) { return (to_bits64(x) & 0x7ff0000000000000ULL) != 0x7ff0000000000000ULL; }
inline dd two_sum(double a, double b) {
  const double s = blunt(a + b), v = s - a;
  return make_dd(s, (a - (s - v)) + (b - v));
}
// a * b exactly (Dekker, splitting by the bits rather than with a fused multiply-add)
inline dd two_prod(double a, double b) {
  const double ah = from_bits64(to_bits64(a) & 0xfffffffff8000000ULL), al = a - ah;
  const double bh = from_bits64(to_bits64(b) & 0xfffffffff8000000ULL), bl = b - bh;
  const double p = a * b;
  return make_dd(p, ((ah * bh - p) + ah * bl + al * bh) + al * bl);
}
// exp(h + l)
inline double dexp2part(double h, double l) {
  if (h != h) return h;
  if (h > 710.0) return dinf();
  if (h < -746.0) return 0.0;
  const double v = h * 1.44269504088896338700;
  const int k = (int)(v < 0.0 ? v - 0.5 : v + 0.5);
  const double r = (h - k * 6.93147180369123816490e-01) - (k * 1.90821492927058770002e-10 - l);
  // Taylor to r^13; |r| <= 0.35
  const double p = 1.0 / 2 + r * (1.0 / 6 + r * (1.0 / 24 + r * (1.0 / 120 + r * (1.0 / 720 + r * (1.0 / 5040 +
                   r * (1.0 / 40320 + r * (1.0 / 362880 + r * (1.0 / 3628800 + r * (1.0 / 39916800 +
                   r * (1.0 / 479001600 + r * (1.0 / 6227020800.0)))))))))));
  const double y = 1.0 + (r + r * r * p);
  if (k > 1023) return y * dpow2i(1023) * dpow2i(k - 1023);
  if (k < -1022) return y * dpow2i(k + 54) * dpow2i(-54);
  return y * dpow2i(k);
}
inline double dexp(double x) { return dexp2part(x, 0.0); }
inline double dexp2(double x) {
  if (x != x) return x;
  if (x >= 1024.0) return dinf();
  if (x < -1076.0) return 0.0;
  const int k = (int)(x < 0.0 ? x - 0.5 : x + 0.5);
  const dd r = two_prod(x - k, 6.93147180559945286227e-01);
  const double y = dexp2part(r.hi, r.lo + (x - k) * 2.31904681384629955842e-17);
  if (k > 1023) return y * dpow2i(1023) * dpow2i(k - 1023);
  if (k < -1022) return y * dpow2i(k + 54) * dpow2i(-54);
  return y * dpow2i(k);
}
// x > 0 and finite as m 2^k, m in (sqrt(1/2), sqrt(2)]
inline double dsplit(double x, int *k) {
  int e = 0;
  if (x < 2.2250738585072014e-308) { x *= 18014398509481984.0; e = -54; }
  const unsigned long long u = to_bits64(x);
  e += (int)(u >> 52) - 1023;
  double m = from_bits64((u & 0x000fffffffffffffULL) | 0x3ff0000000000000ULL);
  if (m > 1.41421356237309514547) { m *= 0.5; e++; }
  *k = e;
  return m;
}
// log(m) - f, f = m - 1: with s = f / (2 + f), log(m) = 2 atanh(s) = f - f^2/2 + s (f^2/2 + 2s^2/3 + 2s^4/5 + ...)
inline double dlog_tail(double f) {
  const double s = f / (2.0 + f), z = s * s, hfsq = 0.5 * f * f;
  const double r = z * (2.0 / 3 + z * (2.0 / 5 + z * (2.0 / 7 + z * (2.0 / 9 + z * (2.0 / 11 + z * (2.0 / 13 +
                   z * (2.0 / 15 + z * (2.0 / 17 + z * (2.0 / 19 + z * (2.0 / 21))))))))));
  return s * (hfsq + r) - hfsq;
}
inline double dlog(double x) {
  if (!(x > 0.0)) return x == 0.0 ? -dinf() : dnan();
  if (x == dinf()) return x;
  int k;
  const double f = dsplit(x, &k) - 1.0;
  return k * 6.93147180369123816490e-01 + ((dlog_tail(f) + k * 1.90821492927058770002e-10) + f);
}
inline double dlog2(double x) {
  if (!(x > 0.0)) return x == 0.0 ? -dinf() : dnan();
  if (x == dinf()) return x;
  int k;
  const double f = dsplit(x, &k) - 1.0;
  return k + (f + dlog_tail(f)) * 1.44269504088896338700;
}
// log(x) to about 70 bits, for pow
inline dd dlog_dd(double x) {
  int k;
  const double m = dsplit(x, &k), f = m - 1.0;
  const dd d = two_sum(m, 1.0);
  const double sh = f / d.hi;
  const dd q = two_prod(sh, d.hi);
  const double sl = (((f - q.hi) - q.lo) - sh * d.lo) / d.hi;
  const dd zz = two_prod(sh, sh);
  const double zh = zz.hi, zl = zz.lo + 2.0 * sh * sl;
  dd t = two_prod(zh, 0.333333333333333314830);  // s^2/3 + s^4/5 + ...
  const double tail = zh * zh * (1.0 / 5 + zh * (1.0 / 7 + zh * (1.0 / 9 + zh * (1.0 / 11 + zh * (1.0 / 13 +
                      zh * (1.0 / 15 + zh * (1.0 / 17 + zh * (1.0 / 19 + zh * (1.0 / 21 + zh * (1.0 / 23))))))))));
  t = two_sum(t.hi, t.lo + zh * 1.85037170770859413132e-17 + zl * 0.333333333333333314830 + tail);
  const dd st = two_prod(sh, t.hi);
  const dd h = two_sum(2.0 * sh, 2.0 * st.hi);
  const double l = h.lo + 2.0 * (st.lo + sh * t.lo + sl * t.hi + sl);
  const dd s = two_sum(k * 6.93147180369123816490e-01, h.hi);
  return two_sum(s.hi, s.lo + l + k * 1.90821492927058770002e-10);
}
inline double dpow(double x, double y) {
  if (y == 0.0 || x == 1.0) return 1.0;
  if (x != x || y != y) return x + y;
  const double ax = dabs(x), ay = dabs(y);
  if (ay == dinf()) return ax == 1.0 ? 1.0 : (ax > 1.0) == (y > 0.0) ? dinf() : 0.0;
  // is y an integer, and an odd one? From 2^53 up every double is an even integer.
  bool whole = ay >= 9007199254740992.0, odd = false;
  if (!whole) {
    const long long n = (long long)ay;
    whole = (double)n == ay;
    odd = whole && (n & 1);
  }
  const bool negative = (to_bits64(x) >> 63) != 0 && odd;
  if (ax == 0.0 || ax == dinf()) {
    const double r = (ax == 0.0) == (y < 0.0) ? dinf() : 0.0;
    return negative ? -r : r;
  }
  if (x < 0.0 && !whole) return dnan();
  const dd l = dlog_dd(ax);
  const double rough = y * l.hi;
  double r;
  if (rough > 710.0) r = dinf();
  else if (rough < -746.0) r = 0.0;
  else {
    const dd p = two_prod(y, l.hi);
    const dd s = two_sum(p.hi, p.lo + y * l.lo);
    r = dexp2part(s.hi, s.lo);
  }
  return negative ? -r : r;
}
// the bits of 2/pi after the point
inline unsigned two_over_pi(int i) {
  const unsigned t[37] = {
      0xa2f9836eu, 0x4e441529u, 0xfc2757d1u, 0xf534ddc0u, 0xdb629599u, 0x3c439041u, 0xfe5163abu, 0xdebbc561u,
      0xb7246e3au, 0x424dd2e0u, 0x06492eeau, 0x09d1921cu, 0xfe1deb1cu, 0xb129a73eu, 0xe88235f5u, 0x2ebb4484u,
      0xe99c7026u, 0xb45f7e41u, 0x3991d639u, 0x835339f4u, 0x9c845f8bu, 0xbdf9283bu, 0x1ff897ffu, 0xde05980fu,
      0xef2f118bu, 0x5a0a6d1fu, 0x6d367ecfu, 0x27cb09b7u, 0x4f463f66u, 0x9e5fea2du, 0x7527bac7u, 0xebe5f17bu,
      0x3d0739f7u, 0x8a5292eau, 0x6bfb5fb1u, 0x1f8d5d08u, 0x56033046u};
  return t[i];
}
// 64 bits of the little-endian number p from bit pos up
inline unsigned long long bits_at(const unsigned *p, int pos) {
  const int w = pos >> 5, s = pos & 31;
  const unsigned long long lo = (unsigned long long)p[w] | ((unsigned long long)p[w + 1] << 32);
  return s ? (lo >> s) | ((unsigned long long)p[w + 2] << (64 - s)) : lo;
}
// a >= 2^20, finite: a - n pi/2 in [-pi/4, pi/4], and n mod 4 (Payne and Hanek)
inline dd reduce_large(double a, int *n) {
  const unsigned long long u = to_bits64(a), mant = (u & 0x000fffffffffffffULL) | 0x0010000000000000ULL;
  const int e = (int)(u >> 52) - 1075;  // a = mant 2^e
  const int first = e < 2 ? 0 : (e - 2) / 32;  // the words before it only add multiples of 4
  const unsigned ml = (unsigned)mant, mh = (unsigned)(mant >> 32);
  unsigned p[10];  // mant times seven words of 2/pi
  for (int i = 0; i < 10; i++) p[i] = 0;
  for (int i = 0; i < 7; i++) {
    const unsigned long long w = two_over_pi(first + 6 - i);
    unsigned long long c = (unsigned long long)p[i] + w * ml;
    p[i] = (unsigned)c;
    c = (c >> 32) + p[i + 1] + w * mh;
    p[i + 1] = (unsigned)c;
    c = (c >> 32) + p[i + 2];
    p[i + 2] = (unsigned)c;
  }
  const int point = 32 * (first + 7) - e;  // the number of fraction bits of the product
  unsigned q = (unsigned)bits_at(p, point) & 3u;
  unsigned long long f = bits_at(p, point - 64), g = bits_at(p, point - 128);
  const bool up = (f >> 63) != 0;  // nearer the next multiple
  if (up) {
    q = (q + 1u) & 3u;
    g = 0ULL - g;
    f = ~f + (g == 0ULL ? 1ULL : 0ULL);
  }
  int shift = 0;
  for (; !(f >> 63) && shift < 120; shift++) {
    f = (f << 1) | (g >> 63);
    g <<= 1;
  }
  const double scale = dpow2i(-shift);
  double h = (double)(f >> 11) * (1.0 / 9007199254740992.0) * scale;                             // 2^-53
  double l = (double)(((f & 0x7ffULL) << 42) | (g >> 22)) * (1.0 / 9007199254740992.0) *          // 2^-106
             (1.0 / 9007199254740992.0) * scale;
  if (up) { h = -h; l = -l; }
  *n = (int)q;
  const dd r = two_prod(h, 1.57079632679489655800);
  return two_sum(r.hi, r.lo + h * 6.12323399573676603587e-17 + l * 1.57079632679489655800);
}
// x - n pi/2 for finite x, and n mod 4
inline dd dreduce(double x, int *n) {
  const double a = dabs(x);
  if (a <= 0.785398163397448278999) { *n = 0; return make_dd(x, 0.0); }
  if (a < 1048576.0) {  // Cody and Waite: pi/2 in three parts of 33 bits and a tail
    const double v = x * 0.636619772367581382433;
    const int k = (int)(v < 0.0 ? v - 0.5 : v + 0.5);
    const dd b = two_sum(x - k * 1.57079632673412561417e+00, -k * 6.07710050630396597660e-11);
    const dd c = two_sum(b.hi, -k * 2.02226624871116645580e-21);
    *n = k & 3;
    return two_sum(c.hi, (b.lo + c.lo) - k * 8.47842766036889956997e-32);
  }
  dd r = reduce_large(a, n);
  if (x < 0.0) { *n = (4 - *n) & 3; r.hi = -r.hi; r.lo = -r.lo; }
  return r;
}
// sin and cos of r.hi + r.lo in [-pi/4, pi/4]: Taylor to r^17 and r^18
inline double ksin(dd r) {
  const double x = r.hi, z = x * x;
  const double p = -1.0 / 6 + z * (1.0 / 120 + z * (-1.0 / 5040 + z * (1.0 / 362880 + z * (-1.0 / 39916800 +
                   z * (1.0 / 6227020800.0 + z * (-1.0 / 1307674368000.0 + z * (1.0 / 355687428096000.0)))))));
  return x + (x * z * p + r.lo * (1.0 - 0.5 * z));
}
inline double kcos(dd r) {
  const double x = r.hi, z = x * x, h = 0.5 * z, w = blunt(1.0 - h);
  const double q = 1.0 / 24 + z * (-1.0 / 720 + z * (1.0 / 40320 + z * (-1.0 / 3628800 + z * (1.0 / 479001600 +
                   z * (-1.0 / 87178291200.0 + z * (1.0 / 20922789888000.0 + z * (-1.0 / 6402373705728000.0)))))));
  return w + (((1.0 - w) - h) + (z * z * q - x * r.lo));
}
inline double dsin(double x) {
  if (!dfinite(x)) return dnan();
  if (dabs(x) < 7.450580596923828125e-9) return x;  // and -0.0
  int n;
  const dd r = dreduce(x, &n);
  const double v = (n & 1) ? kcos(r) : ksin(r);
  return (n & 2) ? -v : v;
}
inline double dcos(double x) {
  if (!dfinite(x)) return dnan();
  int n;
  const dd r = dreduce(x, &n);
  const double v = (n & 1) ? ksin(r) : kcos(r);
  return ((n + 1) & 2) ? -v : v;
}
inline double dtan(double x) {
  if (!dfinite(x)) return dnan();
  if (dabs(x) < 7.450580596923828125e-9) return x;
  int n;
  const dd r = dreduce(x, &n);
  const double s = ksin(r), c = kcos(r);
  return (n & 1) ? -c / s : s / c;
}
}  // namespace details

#define NFCXX_AMP_MORE_MATH                                                                                             \
  inline int isnan(float x) restrict(amp) { return (details::to_bits(x) & 0x7fffffffu) > 0x7f800000u; }                              \
  inline int isinf(float x) restrict(amp) { return (details::to_bits(x) & 0x7fffffffu) == 0x7f800000u; }                             \
  inline int isfinite(float x) restrict(amp) { return (details::to_bits(x) & 0x7f800000u) != 0x7f800000u; }                          \
  inline int signbit(float x) restrict(amp) { return (int)(details::to_bits(x) >> 31); }                                             \
  inline float copysign(float x, float y) restrict(amp) {                                                                            \
    return details::from_bits((details::to_bits(x) & 0x7fffffffu) | (details::to_bits(y) & 0x80000000u));              \
  }                                                                                                                    \
  inline float log10(float x) restrict(amp) { return sycl::log2(x) * 0.30102999566f; }                                               \
  inline float exp10(float x) restrict(amp) { return sycl::exp2(x * 3.32192809489f); }                                               \
  inline float expm1(float x) restrict(amp) { return details::expm1_(x); }                                                          \
  inline float log1p(float x) restrict(amp) { return details::log1p_(x); }                                                           \
  inline float erf(float x) restrict(amp) { return details::erf_(x); }                                                               \
  inline float erfc(float x) restrict(amp) { return details::erfc_(x); }                                                             \
  inline float fma(float x, float y, float z) restrict(amp) { return sycl::fma(x, y, z); }                                           \
  inline float acosh(float x) restrict(amp) { return sycl::log(x + sycl::sqrt(x - 1.0f) * sycl::sqrt(x + 1.0f)); }                   \
  inline float asinh(float x) restrict(amp) {                                                                                        \
    const float a = sycl::fabs(x);                                                                                     \
    return copysign(details::log1p_(a + a * a / (1.0f + sycl::sqrt(a * a + 1.0f))), x);                                    \
  }                                                                                                                    \
  inline float atanh(float x) restrict(amp) { return 0.5f * details::log1p_(2.0f * x / (1.0f - x)); }                                    \
  inline float cbrt(float x) restrict(amp) {                                                                                         \
    if (x == 0.0f || !isfinite(x)) return x;                                                                           \
    float r = copysign(sycl::pow(sycl::fabs(x), 1.0f / 3.0f), x);                                                      \
    return r - (r - x / (r * r)) / 3.0f;                                                                               \
  }                                                                                                                    \
  inline float sinpi(float x) restrict(amp) { return sycl::sin(3.14159265358979f * (x - 2.0f * sycl::round(x * 0.5f))); }            \
  inline float cospi(float x) restrict(amp) { return sycl::cos(3.14159265358979f * (x - 2.0f * sycl::round(x * 0.5f))); }            \
  inline float tanpi(float x) restrict(amp) { return sycl::tan(3.14159265358979f * (x - sycl::round(x))); }                          \
  inline float fdim(float x, float y) restrict(amp) { return x > y ? x - y : 0.0f; }                                                 \
  inline float hypot(float x, float y) restrict(amp) {                                                                               \
    const float a = sycl::fabs(x), b = sycl::fabs(y), m = a > b ? a : b;                                               \
    if (m == 0.0f || !isfinite(m)) return m;                                                                           \
    return m * sycl::sqrt((a / m) * (a / m) + (b / m) * (b / m));                                                      \
  }                                                                                                                    \
  inline float rint(float x) restrict(amp) {                                                                                         \
    if (!(sycl::fabs(x) < 8388608.0f)) return x;                                                                       \
    float f = sycl::floor(x);                                                                                          \
    const float d = x - f;                                                                                             \
    if (d > 0.5f || (d == 0.5f && ((int)f & 1))) f += 1.0f;                                                            \
    return copysign(f, x);                                                                                             \
  }                                                                                                                    \
  inline float nearbyint(float x) restrict(amp) { return rint(x); }                                                                  \
  inline float remainder(float x, float y) restrict(amp) { int q; return details::remquo_(x, y, &q); }                 \
  inline int ilogb(float x) restrict(amp) { return (int)((details::to_bits(x) >> 23) & 0xff) - 127; }                                \
  inline float logb(float x) restrict(amp) { return (float)ilogb(x); }                                                               \
  inline float ldexp(float x, int n) restrict(amp) {                                                                                 \
    n = n > 300 ? 300 : n < -300 ? -300 : n;                                                                           \
    for (; n > 127; n -= 127) x *= details::pow2i(127);                                                                \
    for (; n < -126; n += 126) x *= details::pow2i(-126);                                                              \
    return x * details::pow2i(n);                                                                                      \
  }                                                                                                                    \
  inline float scalb(float x, float n) restrict(amp) { return ldexp(x, (int)n); }                                                    \
  /* normal numbers; a denormal comes back as it is, with exponent 0 */                                                \
  inline float frexp(float x, int *e) restrict(amp) {                                                                                \
    const unsigned u = details::to_bits(x), ex = (u >> 23) & 0xff;                                                     \
    if (ex == 0 || ex == 0xff) { *e = 0; return x; }                                                                   \
    *e = (int)ex - 126;                                                                                                \
    return details::from_bits((u & 0x807fffffu) | 0x3f000000u);                                                        \
  }                                                                                                                    \
  inline float modf(float x, float *whole) restrict(amp) {                                                                           \
    *whole = sycl::trunc(x);                                                                                           \
    return copysign(isinf(x) ? 0.0f : x - *whole, x);                                                                  \
  }                                                                                                                    \
  inline void sincos(float x, float *s, float *c) restrict(amp) { *s = sycl::sin(x); *c = sycl::cos(x); }                            \
  inline float nextafter(float x, float y) restrict(amp) {                                                                           \
    if (isnan(x) || isnan(y)) return x + y;                                                                            \
    if (x == y) return y;                                                                                              \
    if (x == 0.0f) return copysign(details::from_bits(1u), y);                                                         \
    return details::from_bits(details::to_bits(x) + ((x < y) == (x > 0.0f) ? 1 : -1));                                 \
  }                                                                                                                    \
  inline float lgamma(float x) restrict(amp) { return details::lgamma_(x); }                                           \
  inline float tgamma(float x) restrict(amp) { return details::tgamma_(x); }                                           \
  inline float erfinv(float x) restrict(amp) { return details::erfinv_(x); }                                           \
  inline float erfcinv(float x) restrict(amp) { return details::erfcinv_(x); }                                         \
  inline float remquo(float x, float y, int *quo) restrict(amp) { return details::remquo_(x, y, quo); }                \
  /* the standard normal distribution function and its inverse */                                                      \
  inline float phi(float x) restrict(amp) { return 0.5f * details::erfc_(-0.707106781f * x); }                         \
  inline float probit(float p) restrict(amp) { return -1.41421356f * details::erfcinv_(2.0f * p); }                    \
  inline float rcbrt(float x) restrict(amp) { return 1.0f / cbrt(x); }                                                 \
  inline float scalbn(float x, int n) restrict(amp) { return ldexp(x, n); }                                            \
  inline int isnormal(float x) restrict(amp) {                                                                         \
    const unsigned ex = details::to_bits(x) & 0x7f800000u;                                                             \
    return ex != 0 && ex != 0x7f800000u;                                                                               \
  }                                                                                                                    \
  inline int fpclassify(float x) restrict(amp) {                                                                       \
    const unsigned m = details::to_bits(x) & 0x7fffffffu;                                                              \
    return m > 0x7f800000u ? FP_NAN : m == 0x7f800000u ? FP_INFINITE : m >= 0x00800000u ? FP_NORMAL                    \
           : m ? FP_SUBNORMAL : FP_ZERO;                                                                               \
  }                                                                                                                    \
  inline float nanf(int payload) restrict(amp) { return details::from_bits(0x7fc00000u | ((unsigned)payload & 0x3fffffu)); }\
  inline float log10f(float x) restrict(amp) { return log10(x); }                                                      \
  inline float exp10f(float x) restrict(amp) { return exp10(x); }                                                      \
  inline float expm1f(float x) restrict(amp) { return expm1(x); }                                                      \
  inline float log1pf(float x) restrict(amp) { return log1p(x); }                                                      \
  inline float erff(float x) restrict(amp) { return erf(x); }                                                          \
  inline float erfcf(float x) restrict(amp) { return erfc(x); }                                                        \
  inline float acoshf(float x) restrict(amp) { return acosh(x); }                                                      \
  inline float asinhf(float x) restrict(amp) { return asinh(x); }                                                      \
  inline float atanhf(float x) restrict(amp) { return atanh(x); }                                                      \
  inline float cbrtf(float x) restrict(amp) { return cbrt(x); }                                                        \
  inline float sinpif(float x) restrict(amp) { return sinpi(x); }                                                      \
  inline float cospif(float x) restrict(amp) { return cospi(x); }                                                      \
  inline float tanpif(float x) restrict(amp) { return tanpi(x); }                                                      \
  inline float rintf(float x) restrict(amp) { return rint(x); }                                                        \
  inline float nearbyintf(float x) restrict(amp) { return nearbyint(x); }                                              \
  inline float logbf(float x) restrict(amp) { return logb(x); }                                                        \
  inline float lgammaf(float x) restrict(amp) { return lgamma(x); }                                                    \
  inline float tgammaf(float x) restrict(amp) { return tgamma(x); }                                                    \
  inline float erfinvf(float x) restrict(amp) { return erfinv(x); }                                                    \
  inline float erfcinvf(float x) restrict(amp) { return erfcinv(x); }                                                  \
  inline float phif(float x) restrict(amp) { return phi(x); }                                                          \
  inline float probitf(float x) restrict(amp) { return probit(x); }                                                    \
  inline float rcbrtf(float x) restrict(amp) { return rcbrt(x); }                                                      \
  inline float copysignf(float x, float y) restrict(amp) { return copysign(x, y); }                                    \
  inline float fdimf(float x, float y) restrict(amp) { return fdim(x, y); }                                            \
  inline float hypotf(float x, float y) restrict(amp) { return hypot(x, y); }                                          \
  inline float remainderf(float x, float y) restrict(amp) { return remainder(x, y); }                                  \
  inline float nextafterf(float x, float y) restrict(amp) { return nextafter(x, y); }                                  \
  inline float fmaf(float x, float y, float z) restrict(amp) { return fma(x, y, z); }                                  \
  inline int ilogbf(float x) restrict(amp) { return ilogb(x); }                                                        \
  inline int signbitf(float x) restrict(amp) { return signbit(x); }                                                    \
  inline float ldexpf(float x, int n) restrict(amp) { return ldexp(x, n); }                                            \
  inline float scalbf(float x, float n) restrict(amp) { return scalb(x, n); }                                          \
  inline float scalbnf(float x, int n) restrict(amp) { return scalbn(x, n); }                                          \
  inline float frexpf(float x, int *e) restrict(amp) { return frexp(x, e); }                                           \
  inline float modff(float x, float *whole) restrict(amp) { return modf(x, whole); }                                   \
  inline void sincosf(float x, float *s, float *c) restrict(amp) { sincos(x, s, c); }                                  \
  inline float remquof(float x, float y, int *quo) restrict(amp) { return remquo(x, y, quo); }

namespace fast_math {
NFCXX_AMP_MORE_MATH
inline float nan(int payload) restrict(amp) { return nanf(payload); }
}
namespace precise_math {
NFCXX_AMP_MORE_MATH
inline double nan(int payload) restrict(amp) {
  return details::from_bits64(0x7ff8000000000000ULL | (unsigned long long)(unsigned)payload);
}
// The SYCL layer has double math on the host only: the double functions are written out.
inline double fabs(double x) restrict(amp) { return x < 0.0 ? -x : x == 0.0 ? 0.0 : x; }
// to the nearest integer, ties to even, by the bits: a Vulkan driver may simplify (x + 2^52) - 2^52 to x
inline double rint(double x) restrict(amp) {
  unsigned long long u = details::to_bits64(x);
  const unsigned long long sign = u & 0x8000000000000000ULL;
  u ^= sign;
  const int e = (int)(u >> 52) - 1023;
  if (e >= 52) return x;  // no fraction bits: large, infinite or NaN
  if (e < 0) return details::from_bits64(sign | (e == -1 && u != 0x3fe0000000000000ULL ? 0x3ff0000000000000ULL : 0ULL));
  const unsigned long long one = 1ULL << (52 - e), half = one >> 1, rest = u & (one - 1ULL);
  u -= rest;
  if (rest > half || (rest == half && (u & one))) u += one;  // at e = 0 that bit is the exponent's last, which is set
  return details::from_bits64(sign | u);
}
inline double floor(double x) restrict(amp) { const double r = rint(x); return r > x ? r - 1.0 : r; }
inline double ceil(double x) restrict(amp) { const double r = rint(x); return r < x ? r + 1.0 : r; }
inline double trunc(double x) restrict(amp) { return x < 0.0 ? ceil(x) : floor(x); }
inline double round(double x) restrict(amp) {
  const double t = trunc(x), d = x - t;
  return d >= 0.5 ? t + 1.0 : d <= -0.5 ? t - 1.0 : t;
}
inline double fmin(double x, double y) restrict(amp) { return y < x || x != x ? y : x; }
inline double fmax(double x, double y) restrict(amp) { return x < y || x != x ? y : x; }
// two Newton steps from the float result
inline double sqrt(double x) restrict(amp) {
  if (!(x > 0.0) || !details::dfinite(x)) return x >= 0.0 ? x : (double)sycl::sqrt(-1.0f);
  double scale = 1.0, v = x;
  // into float's range, by powers of 4 so that no bit is lost
  while (v > 1.2676506002282294e30) { v *= 7.888609052210118e-31; scale *= 1125899906842624.0; }  // 2^100, 2^-100, 2^50
  while (v < 7.888609052210118e-31) { v *= 1.2676506002282294e30; scale *= 8.881784197001252e-16; }
  double r = (double)sycl::sqrt((float)v);
  r = 0.5 * (r + v / r);
  r = 0.5 * (r + v / r);
  return r * scale;
}
inline double rsqrt(double x) restrict(amp) { return 1.0 / sqrt(x); }
inline double exp(double x) restrict(amp) { return details::dexp(x); }
inline double exp2(double x) restrict(amp) { return details::dexp2(x); }
inline double log(double x) restrict(amp) { return details::dlog(x); }
inline double log2(double x) restrict(amp) { return details::dlog2(x); }
inline double sin(double x) restrict(amp) { return details::dsin(x); }
inline double cos(double x) restrict(amp) { return details::dcos(x); }
inline double tan(double x) restrict(amp) { return details::dtan(x); }
inline double pow(double x, double y) restrict(amp) { return details::dpow(x, y); }
}  // namespace precise_math
#undef NFCXX_AMP_MORE_MATH

namespace direct3d {
// HLSL's noise: gradient noise of one coordinate, in [-1, 1] and 0 at the integers. The values are not Direct3D's.
inline float noise(float x) restrict(amp) { return details::noise_(x); }
}  // namespace direct3d

}  // namespace Concurrency

#endif
