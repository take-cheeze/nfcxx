/* Correctly rounded sin, cos, atan2 and hypot, and glibc's pow, for a runtime on a target whose libm is not glibc's
 * (docs/notes/mrbbc-pathb.md, "The C backend and the Wio Terminal"). mrbrt.c includes this file on a target that is not
 * hosted (not __unix__, __APPLE__ or _WIN32: the Wio Terminal's newlib); a hosted build keeps its libm. It needs only
 * C99 with GCC's (or Clang's) __builtin_clzll, 64-bit integers and IEEE binary64 doubles in round-to-nearest; it uses no
 * __int128, no fenv and no hardware fma, so it builds for a 32-bit Cortex-M4F with soft double precision.
 *
 * Why: the lower suite's expected outputs are mruby's on x86-64 glibc. newlib's sin, cos, atan2, hypot and pow (fdlibm's,
 * on a Cortex-M4F) differ from glibc's in the last bit on 3% to 18% of the inputs, and its fma is not fused.
 *
 * - sin and cos (mrbbc_crm_sin, mrbbc_crm_cos, mrbbc_crm_sincos), atan2 (mrbbc_crm_atan2) and hypot (mrbbc_crm_hypot):
 *   CORE-MATH's correctly rounded binary64 functions (https://core-math.gitlabpages.inria.fr/), from the CORE-MATH
 *   sources vendored by the core-math-sys 1.4.0 crate (src/binary64/sincos/sincos.c, atan2/atan2.c and tint.h,
 *   hypot/hypot.c). glibc 2.39's sin, cos, atan2 and hypot are not always correctly rounded, so these agree with glibc
 *   on all but about 0.1% (sin, cos, atan2) and 0.6% (hypot) of the inputs, where glibc is off by one ulp.
 * - pow (mrbbc_crm_pow): Arm's optimized-routines pow, which is glibc's (and musl's) pow, from musl 1.2.5
 *   (src/math/pow.c, pow_data.c, exp_data.c), with the multiply-adds that GCC contracts in glibc's x86-64 FMA build
 *   (e_pow-fma.c) written as fma: it gives glibc's results on x86-64 with FMA.
 * - fma (mrbbc_crm_fma): musl 1.2.5's src/math/fma.c (exact, with integer arithmetic).
 *
 * The port's changes: the 128-bit integers are pairs of 64-bit words (crm_u128), fma is mrbbc_crm_fma, only
 * round-to-nearest is handled, and errno, the floating-point exception flags and the "unexpected worst case" report of
 * atan2 are left out. The results are those of the original code: tests/mrbbc/runtime/crmath_test.c compares them with
 * the host's libm.
 *
 * CORE-MATH is distributed under the MIT license:
 *
 *   Copyright (c) 2022-2024 Paul Zimmermann and Tom Hubrecht (sincos)
 *   Copyright (c) 2024-2025 Paul Zimmermann and Alexei Sibidanov (atan2)
 *   Copyright (c) 2022-2026 Alexei Sibidanov (hypot)
 *
 *   This file is part of the CORE-MATH project (https://core-math.gitlabpages.inria.fr/).
 *
 *   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
 *   documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
 *   rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
 *   persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 *   The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
 *   Software.
 *
 *   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
 *   WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
 *   COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 *   OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * musl's pow and its data are "Copyright (c) 2018, Arm Limited. SPDX-License-Identifier: MIT"; musl's fma is musl's,
 * under its MIT license:
 *
 *   Copyright (c) 2005-2020 Rich Felker, et al.
 *
 *   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
 *   documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
 *   rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
 *   persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 *   The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
 *   Software.
 *
 *   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
 *   WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
 *   COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 *   OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */
#include <float.h>
#include <math.h>
#include <stdint.h>

double mrbbc_crm_fma(double x, double y, double z);
void mrbbc_crm_sincos(double x, double *s, double *c);
double mrbbc_crm_sin(double x);
double mrbbc_crm_cos(double x);
double mrbbc_crm_atan2(double y, double x);
double mrbbc_crm_hypot(double x, double y);
double mrbbc_crm_pow(double x, double y);

typedef union { double f; uint64_t u; } b64u64_u;

/* ---- 128-bit unsigned integers as two 64-bit words, and a 64 x 64 -> 128-bit product ---- */

typedef struct { uint64_t hi, lo; } crm_u128;

static void crm_mul64(uint64_t *hi, uint64_t *lo, uint64_t x, uint64_t y) {
  uint64_t xlo = (uint32_t)x, xhi = x >> 32;
  uint64_t ylo = (uint32_t)y, yhi = y >> 32;
  uint64_t t1 = xlo * ylo, m1 = xlo * yhi, m2 = xhi * ylo, t3 = xhi * yhi;
  uint64_t mid = (t1 >> 32) + (uint32_t)m1 + (uint32_t)m2; /* < 3 * 2^32 */
  *lo = (mid << 32) | (uint32_t)t1;
  *hi = t3 + (m1 >> 32) + (m2 >> 32) + (mid >> 32);
}

static crm_u128 u128_mul(uint64_t x, uint64_t y) {
  crm_u128 r;
  crm_mul64(&r.hi, &r.lo, x, y);
  return r;
}

static crm_u128 u128_make(uint64_t hi, uint64_t lo) {
  crm_u128 r;
  r.hi = hi;
  r.lo = lo;
  return r;
}

static crm_u128 u128_add(crm_u128 a, crm_u128 b) {
  crm_u128 r;
  r.lo = a.lo + b.lo;
  r.hi = a.hi + b.hi + (r.lo < a.lo);
  return r;
}

static crm_u128 u128_sub(crm_u128 a, crm_u128 b) {
  crm_u128 r;
  r.lo = a.lo - b.lo;
  r.hi = a.hi - b.hi - (a.lo < b.lo);
  return r;
}

/* a << k and a >> k for 0 <= k < 128 */
static crm_u128 u128_shl(crm_u128 a, unsigned k) {
  crm_u128 r;
  if (k == 0) return a;
  if (k < 64) {
    r.hi = (a.hi << k) | (a.lo >> (64 - k));
    r.lo = a.lo << k;
  } else {
    r.hi = a.lo << (k - 64);
    r.lo = 0;
  }
  return r;
}

static crm_u128 u128_shr(crm_u128 a, unsigned k) {
  crm_u128 r;
  if (k == 0) return a;
  if (k < 64) {
    r.lo = (a.lo >> k) | (a.hi << (64 - k));
    r.hi = a.hi >> k;
  } else {
    r.lo = a.hi >> (k - 64);
    r.hi = 0;
  }
  return r;
}

static int u128_cmp(crm_u128 a, crm_u128 b) {
  if (a.hi != b.hi) return a.hi > b.hi ? 1 : -1;
  return (a.lo > b.lo) - (a.lo < b.lo);
}

/* ---- fma: musl 1.2.5 src/math/fma.c ---- */

#define CRM_ZEROINFNAN (0x7ff - 0x3ff - 52 - 1)

struct crm_num { uint64_t m; int e; int sign; };

static struct crm_num crm_fma_normalize(double x) {
  b64u64_u t;
  struct crm_num n;
  uint64_t ix;
  int e, sign;
  t.f = x;
  ix = t.u;
  e = (int)(ix >> 52);
  sign = e & 0x800;
  e &= 0x7ff;
  if (!e) {
    t.f = x * 0x1p63;
    ix = t.u;
    e = (int)(ix >> 52) & 0x7ff;
    e = e ? e - 63 : 0x800;
  }
  ix &= (1ull << 52) - 1;
  ix |= 1ull << 52;
  ix <<= 1;
  e -= 0x3ff + 52 + 1;
  n.m = ix;
  n.e = e;
  n.sign = sign;
  return n;
}

double mrbbc_crm_fma(double x, double y, double z) {
  /* normalize so top 10bits and last bit are 0 */
  struct crm_num nx, ny, nz;
  uint64_t rhi, rlo, zhi, zlo;
  int e, d, sign, samesign, nonzero;
  int64_t i;
  double r;
  nx = crm_fma_normalize(x);
  ny = crm_fma_normalize(y);
  nz = crm_fma_normalize(z);

  if (nx.e >= CRM_ZEROINFNAN || ny.e >= CRM_ZEROINFNAN) return x * y + z;
  if (nz.e >= CRM_ZEROINFNAN) {
    if (nz.e > CRM_ZEROINFNAN) /* z==0: x*y is not zero (musl's x*y + z gives +0 for a product that rounds to -0) */
      return x * y;
    return z;
  }

  /* mul: r = x*y */
  crm_mul64(&rhi, &rlo, nx.m, ny.m);
  /* either top 20 or 21 bits of rhi and last 2 bits of rlo are 0 */

  /* align exponents */
  e = nx.e + ny.e;
  d = nz.e - e;
  /* shift bits z<<=kz, r>>=kr, so kz+kr == d, set e = e+kr (== ez-kz) */
  if (d > 0) {
    if (d < 64) {
      zlo = nz.m << d;
      zhi = nz.m >> (64 - d);
    } else {
      zlo = 0;
      zhi = nz.m;
      e = nz.e - 64;
      d -= 64;
      if (d == 0) {
      } else if (d < 64) {
        rlo = rhi << (64 - d) | rlo >> d | !!(rlo << (64 - d));
        rhi = rhi >> d;
      } else {
        rlo = 1;
        rhi = 0;
      }
    }
  } else {
    zhi = 0;
    d = -d;
    if (d == 0) {
      zlo = nz.m;
    } else if (d < 64) {
      zlo = nz.m >> d | !!(nz.m << (64 - d));
    } else {
      zlo = 1;
    }
  }

  /* add */
  sign = nx.sign ^ ny.sign;
  samesign = !(sign ^ nz.sign);
  nonzero = 1;
  if (samesign) {
    /* r += z */
    rlo += zlo;
    rhi += zhi + (rlo < zlo);
  } else {
    /* r -= z */
    uint64_t t = rlo;
    rlo -= zlo;
    rhi = rhi - zhi - (t < rlo);
    if (rhi >> 63) {
      rlo = -rlo;
      rhi = -rhi - !!rlo;
      sign = !sign;
    }
    nonzero = !!rhi;
  }

  /* set rhi to top 63bit of the result (last bit is sticky) */
  if (nonzero) {
    e += 64;
    d = __builtin_clzll(rhi) - 1;
    /* note: d > 0 */
    rhi = rhi << d | rlo >> (64 - d) | !!(rlo << d);
  } else if (rlo) {
    d = __builtin_clzll(rlo) - 1;
    if (d < 0)
      rhi = rlo >> 1 | (rlo & 1);
    else
      rhi = rlo << d;
  } else {
    /* exact +-0 */
    return x * y + z;
  }
  e -= d;

  /* convert to double */
  i = (int64_t)rhi; /* i is in [1<<62,(1<<63)-1] */
  if (sign) i = -i;
  r = (double)i; /* |r| is in [0x1p62,0x1p63] */

  if (e < -1022 - 62) {
    /* result is subnormal before rounding */
    if (e == -1022 - 63) {
      double c = 0x1p63;
      if (sign) c = -c;
      if (r == c) {
        /* min normal after rounding */
        float fltmin = (float)(0x0.ffffff8p-63 * FLT_MIN * r);
        return DBL_MIN / FLT_MIN * fltmin;
      }
      /* one bit is lost when scaled, add another top bit to
         only round once at conversion if it is inexact */
      if (rhi << 53) {
        i = (int64_t)(rhi >> 1 | (rhi & 1) | 1ull << 62);
        if (sign) i = -i;
        r = (double)i;
        r = 2 * r - c; /* remove top bit */
      }
    } else {
      /* only round once when scaled */
      d = 10;
      i = (int64_t)((rhi >> d | !!(rhi << (64 - d))) << d);
      if (sign) i = -i;
      r = (double)i;
    }
  }
  return scalbn(r, e);
}

#define CRM_FMA mrbbc_crm_fma

/* ---- sin and cos: CORE-MATH src/binary64/sincos/sincos.c ---- */

typedef struct { uint64_t hi, lo; int64_t ex; uint64_t sgn; } dint64_t;

static crm_u128 dint_r(const dint64_t *a) { return u128_make(a->hi, a->lo); }

static void dint_set_r(dint64_t *a, crm_u128 r) {
  a->hi = r.hi;
  a->lo = r.lo;
}

// Extract both the mantissa and exponent of a double
static void fast_extract(int64_t *e, uint64_t *m, double x) {
  b64u64_u _x;
  _x.f = x;
  *e = (_x.u >> 52) & 0x7ff;
  *m = (_x.u & (~0ull >> 12)) + (*e ? (1ull << 52) : 0);
  *e = *e - 0x3fe;
}

// Return non-zero if a = 0
static int dint_zero_p(const dint64_t *a) { return a->hi == 0; }

static int crm_cmp(int64_t a, int64_t b) { return (a > b) - (a < b); }

/* ZERO is a dint64_t representation of 0, which ensures that
   dint_tod(ZERO) = 0 */
static const dint64_t sc_ZERO = {.hi = 0x0, .lo = 0x0, .ex = -1076, .sgn = 0x0};
// MAGIC is a dint64_t representation of 1/2^11
static const dint64_t sc_MAGIC = {.hi = 0x8000000000000000ull, .lo = 0x0, .ex = -10, .sgn = 0x0};

// Compare the absolute values of a and b
static int cmp_dint_abs(const dint64_t *a, const dint64_t *b) {
  int c1;
  if (dint_zero_p(a)) return dint_zero_p(b) ? 0 : -1;
  if (dint_zero_p(b)) return +1;
  c1 = crm_cmp(a->ex, b->ex);
  return c1 ? c1 : u128_cmp(dint_r(a), dint_r(b));
}

// Add two dint64_t values, with error bounded by 2 ulps (ulp_128)
// (more precisely 1 ulp when a and b have same sign, 2 ulps otherwise)
// Moreover, when Sterbenz theorem applies, i.e., |b| <= |a| <= 2|b|
// and a,b are of different signs, there is no error, i.e., r = a-b.
static void add_dint(dint64_t *r, const dint64_t *a_in, const dint64_t *b_in) {
  dint64_t a = *a_in, b = *b_in, res;
  crm_u128 A, B, C;
  uint64_t k, sgn;
  if (!(a.hi | a.lo)) {
    *r = b;
    return;
  }

  switch (cmp_dint_abs(&a, &b)) {
  case 0:
    if (a.sgn ^ b.sgn) {
      *r = sc_ZERO;
      return;
    }
    res = a;
    res.ex++;
    *r = res;
    return;

  case -1: // |A| < |B|
    {
      // swap operands
      dint64_t tmp = a;
      a = b;
      b = tmp;
      break; // fall through the case |A| > |B|
    }
  }

  // From now on, |A| > |B| thus a.ex >= b.ex

  A = dint_r(&a);
  B = dint_r(&b);
  k = (uint64_t)(a.ex - b.ex);

  if (k > 0) B = (k < 128) ? u128_shr(B, (unsigned)k) : u128_make(0, 0);

  sgn = a.sgn;

  res.ex = a.ex; /* tentative exponent for the result */

  if (a.sgn ^ b.sgn) {
    uint64_t ch, ex;
    /* a and b have different signs C = A + (-B)
       Sterbenz case |a|/2 <= |b| <= |a| can occur only when:
       * k=0: then B is not truncated, and C is exact below
       * k=1 and ex>0 below: then we ensure C is exact
     */
    C = u128_sub(A, B);
    ch = C.hi;
    /* We can't have C=0 here since we excluded the case |A| = |B|,
       thus __builtin_clzll(C) is well-defined below. */
    ex = ch ? (uint64_t)__builtin_clzll(ch) : 64 + (uint64_t)__builtin_clzll(C.lo);
    /* The error from the truncated part of B (1 ulp) is multiplied by 2^ex,
       thus by 2 ulps when ex <= 1. */
    if (ex > 0) {
      if (k == 1) /* Sterbenz case */
        C = u128_sub(u128_shl(A, (unsigned)ex), u128_shl(dint_r(&b), (unsigned)(ex - 1)));
      else
        C = u128_sub(u128_shl(A, (unsigned)ex), u128_shl(B, (unsigned)ex));
      res.ex -= (int64_t)ex;
      ex = (uint64_t)__builtin_clzll(C.hi);
      /* Fall through with the code for ex = 0. */
    }
    C = u128_shl(C, (unsigned)ex);
    res.ex -= (int64_t)ex;
  } else {
    C = u128_add(A, B);
    if (u128_cmp(C, A) < 0) {
      C = u128_shr(C, 1);
      C.hi |= 1ull << 63;
      res.ex++;
    }
  }

  res.sgn = sgn;
  dint_set_r(&res, C);
  *r = res;
}

// Multiply two dint64_t numbers, with error bounded by 6 ulps
// on the 128-bit floating-point numbers.
static void mul_dint(dint64_t *r, const dint64_t *a, const dint64_t *b) {
  dint64_t res;
  crm_u128 m1, m2, rr;
  uint64_t ex;

  /* compute the two middle terms */
  m1 = u128_mul(a->hi, b->lo);
  m2 = u128_mul(a->lo, b->hi);

  /* put the 128-bit product of the high terms in r */
  rr = u128_mul(a->hi, b->hi);

  /* there can be no overflow in the following addition */
  rr = u128_add(rr, u128_make(0, m1.hi));
  rr = u128_add(rr, u128_make(0, m2.hi));

  // Ensure that r->hi starts with a 1
  ex = rr.hi >> 63;
  rr = u128_shl(rr, (unsigned)(1 - ex));

  // Exponent and sign
  res.ex = a->ex + b->ex + (int64_t)ex - 1;
  res.sgn = a->sgn ^ b->sgn;
  dint_set_r(&res, rr);
  *r = res;
}

// Multiply two dint64_t numbers, assuming the low part of b is zero
// with error bounded by 2 ulps
static void mul_dint_21(dint64_t *r, const dint64_t *a, const dint64_t *b) {
  dint64_t res;
  crm_u128 hi = u128_mul(a->hi, b->hi), lo = u128_mul(a->lo, b->hi), rr;
  uint64_t ex;

  rr = u128_add(hi, u128_make(0, lo.hi));

  // Ensure that r->hi starts with a 1
  ex = rr.hi >> 63;
  rr = u128_shl(rr, (unsigned)(1 - ex));

  // Exponent and sign
  res.ex = a->ex + b->ex + (int64_t)ex - 1;
  res.sgn = a->sgn ^ b->sgn;
  dint_set_r(&res, rr);
  *r = res;
}

// Convert a non-zero double to the corresponding dint64_t value
static void dint_fromd(dint64_t *a, double b) {
  uint32_t t;
  fast_extract(&a->ex, &a->hi, b);

  /* |b| = 2^(ex-52)*hi */

  t = (uint32_t)__builtin_clzll(a->hi);

  a->sgn = b < 0.0;
  a->hi = a->hi << t;
  a->ex = a->ex - (t > 11 ? t - 12 : 0);
  /* b = 2^ex*hi/2^64 where 1/2 <= hi/2^64 < 1 */
  a->lo = 0;
}

static void subnormalize_dint(dint64_t *a) {
  uint64_t ex, hi, md, lo;
  if (a->ex > -1023) return;

  ex = (uint64_t)(-(1011 + a->ex));

  hi = a->hi >> ex;
  md = (a->hi >> (ex - 1)) & 0x1;
  lo = (a->hi & (~0ull >> ex)) || a->lo;

  /* round to nearest */
  hi += lo ? md : hi & md;

  a->hi = hi << ex;
  a->lo = 0;

  if (!a->hi) {
    a->ex++;
    a->hi = (1ull << 63);
  }
}

// Convert a dint64_t value to a double
static double dint_tod(dint64_t *a) {
  b64u64_u r, e;
  double rd = 0.0;
  subnormalize_dint(a);

  r.u = (a->hi >> 11) | (0x3ffull << 52);

  if ((a->hi >> 10) & 0x1) rd += 0x1p-53;

  if (a->hi & 0x3ff || a->lo) rd += 0x1p-54;

  if (a->sgn) rd = -rd;

  r.u = r.u | a->sgn << 63;
  r.f += rd;

  if (a->ex > -1022) { // The result is a normal double
    if (a->ex > 1024) {
      if (a->ex == 1025) {
        r.f = r.f * 0x1p+1;
        e.f = 0x1p+1023;
      } else {
        r.f = 0x1.fffffffffffffp+1023;
        e.f = 0x1.fffffffffffffp+1023;
      }
    } else
      e.u = (uint64_t)((a->ex + 1022) & 0x7ff) << 52;
  } else {
    if (a->ex < -1073) {
      if (a->ex == -1074) {
        r.f = r.f * 0x1p-1;
        e.f = 0x1p-1074;
      } else {
        r.f = 0x0.0000000000001p-1022;
        e.f = 0x0.0000000000001p-1022;
      }
    } else {
      e.u = 1ull << (a->ex + 1073);
    }
  }

  return r.f * e.f;
}

/* This table approximates 1/(2pi) downwards with precision 1280:
   1/(2*pi) ~ T[0]/2^64 + T[1]/2^128 + ... + T[i]/2^((i+1)*64) + ...
   Computed with computeT() from sin.sage. */
static const uint64_t sc_T[20] = {
  0x28be60db9391054aull, // i=0
   0x7f09d5f47d4d3770ull,
   0x36d8a5664f10e410ull,
   0x7f9458eaf7aef158ull,
   0x6dc91b8e909374b8ull,
   0x1924bba82746487ull, // i=5
   0x3f877ac72c4a69cfull,
   0xba208d7d4baed121ull,
   0x3a671c09ad17df90ull,
   0x4e64758e60d4ce7dull,
   0x272117e2ef7e4a0eull, // i=10
   0xc7fe25fff7816603ull,
   0xfbcbc462d6829b47ull,
   0xdb4d9fb3c9f2c26dull,
   0xd3d18fd9a797fa8bull,
   0x5d49eeb1faf97c5eull, // i=15
   0xcf41ce7de294a4baull,
   0x9afed7ec47e35742ull,
   0x1580cc11bf1edaeaull,
   0xfc33ef0826bd0d87ull, // i=19
};

/* Table containing 128-bit approximations of sin2pi(i/2^11) for 0 <= i < 256
   (to nearest).
   Each entry is to be interpreted as (hi/2^64+lo/2^128)*2^ex*(-1)*sgn.
   Generated with computeS() from sin.sage. */
static const dint64_t sc_S[256] = {
  {.hi = 0x0, .lo = 0x0, .ex = 128, .sgn=0},
  {.hi = 0xc90fc5f66525d257ull, .lo = 0x480f7956b6470765ull, .ex = -8, .sgn=0},
  {.hi = 0xc90f87f3380388d5ull, .lo = 0xcb3ff35bd4d81baaull, .ex = -7, .sgn=0},
  {.hi = 0x96cb587284b81770ull, .lo = 0xb767005691b9d9d1ull, .ex = -6, .sgn=0},
  {.hi = 0xc90e8fe6f63c2330ull, .lo = 0xf1d7d06db39ea9fcull, .ex = -6, .sgn=0},
  {.hi = 0xfb514b55ccbe541aull, .lo = 0xd784e031f9af76d6ull, .ex = -6, .sgn=0},
  {.hi = 0x96c9b5df1877e9b5ull, .lo = 0xf91ee371d6467dcaull, .ex = -5, .sgn=0},
  {.hi = 0xafea690fd5912ef3ull, .lo = 0xf56e3c87ae3c56dfull, .ex = -5, .sgn=0},
  {.hi = 0xc90aafbd1b33efc9ull, .lo = 0xc539edcbfda0cf2cull, .ex = -5, .sgn=0},
  {.hi = 0xe22a7a6729d8e453ull, .lo = 0x850021e392744a4full, .ex = -5, .sgn=0},
  {.hi = 0xfb49b98e8e7807f6ull, .lo = 0xb21ccebc9caac3ull, .ex = -5, .sgn=0},
  {.hi = 0x8a342eda160bf5aeull, .lo = 0xde5b1068d174be9cull, .ex = -4, .sgn=0},
  {.hi = 0x96c32baca2ae68b4ull, .lo = 0x37b2dd49d5fca3c0ull, .ex = -4, .sgn=0},
  {.hi = 0xa351cb7fc30bc889ull, .lo = 0xb56007d16d4ad5a3ull, .ex = -4, .sgn=0},
  {.hi = 0xafe00694866a1b44ull, .lo = 0xcd34d2751c2e1da7ull, .ex = -4, .sgn=0},
  {.hi = 0xbc6dd52c3a342eb5ull, .lo = 0xf10bfca3d6464012ull, .ex = -4, .sgn=0},
  {.hi = 0xc8fb2f886ec09f37ull, .lo = 0x6a17954b2b7c5171ull, .ex = -4, .sgn=0},
  {.hi = 0xd5880deafc18b534ull, .lo = 0x73d1472472f4a390ull, .ex = -4, .sgn=0},
  {.hi = 0xe214689606bf1676ull, .lo = 0x438b4a73aecd2541ull, .ex = -4, .sgn=0},
  {.hi = 0xeea037cc04764844ull, .lo = 0xc4e92d01a2f42935ull, .ex = -4, .sgn=0},
  {.hi = 0xfb2b73cfc106ff68ull, .lo = 0xf0a0e36a000c7350ull, .ex = -4, .sgn=0},
  {.hi = 0x83db0a7231831d8full, .lo = 0x60e782313f6161afull, .ex = -3, .sgn=0},
  {.hi = 0x8a2009a6b84d9402ull, .lo = 0x77724a2b2a669bc4ull, .ex = -3, .sgn=0},
  {.hi = 0x9064b3a76a22640cull, .lo = 0x56e0a8b0d177b55dull, .ex = -3, .sgn=0},
  {.hi = 0x96a9049670cfae65ull, .lo = 0xf77574094d3c35c4ull, .ex = -3, .sgn=0},
  {.hi = 0x9cecf8962d14c822ull, .lo = 0x50ffe4f5caa7f1faull, .ex = -3, .sgn=0},
  {.hi = 0xa3308bc93904ad69ull, .lo = 0xdec1b7f2768bdafaull, .ex = -3, .sgn=0},
  {.hi = 0xa973ba526a6850d9ull, .lo = 0x76f8c63986598c79ull, .ex = -3, .sgn=0},
  {.hi = 0xafb68054d520c60bull, .lo = 0xfdd2fc0936594c2dull, .ex = -3, .sgn=0},
  {.hi = 0xb5f8d9f3cd8945d6ull, .lo = 0x924bef13600f9852ull, .ex = -3, .sgn=0},
  {.hi = 0xbc3ac352ead90abeull, .lo = 0xeb13e106732687f1ull, .ex = -3, .sgn=0},
  {.hi = 0xc27c389609850433ull, .lo = 0xb228a03916371f6full, .ex = -3, .sgn=0},
  {.hi = 0xc8bd35e14da15f0eull, .lo = 0xc7396c894bbf7389ull, .ex = -3, .sgn=0},
  {.hi = 0xcefdb7592542e1e9ull, .lo = 0x6b47b8c44e5b037eull, .ex = -3, .sgn=0},
  {.hi = 0xd53db9224ae01bcaull, .lo = 0x7337412cf70716cbull, .ex = -3, .sgn=0},
  {.hi = 0xdb7d3761c7b263b6ull, .lo = 0xbb286d23e11c8337ull, .ex = -3, .sgn=0},
  {.hi = 0xe1bc2e3cf616a7acull, .lo = 0x31883b30137c6e62ull, .ex = -3, .sgn=0},
  {.hi = 0xe7fa99d983ee098full, .lo = 0xeeb8f9c33340a2f2ull, .ex = -3, .sgn=0},
  {.hi = 0xee38765d74fe4897ull, .lo = 0xed16b994af6c18aeull, .ex = -3, .sgn=0},
  {.hi = 0xf475bfef2551f5b9ull, .lo = 0x14e1a5488eaeab96ull, .ex = -3, .sgn=0},
  {.hi = 0xfab272b54b9871a2ull, .lo = 0x704729ae56d78a37ull, .ex = -3, .sgn=0},
  {.hi = 0x8077456b7dc2d967ull, .lo = 0x3eac8308f1113e5eull, .ex = -2, .sgn=0},
  {.hi = 0x8395023dd418e919ull, .lo = 0xdb1f70118c9c2198ull, .ex = -2, .sgn=0},
  {.hi = 0x86b26de5933c2e8eull, .lo = 0xc5a9decdfaad4db5ull, .ex = -2, .sgn=0},
  {.hi = 0x89cf8676d7abb55bull, .lo = 0x97965c9860c34e44ull, .ex = -2, .sgn=0},
  {.hi = 0x8cec4a05f12739e8ull, .lo = 0xdcdca90cc73b116aull, .ex = -2, .sgn=0},
  {.hi = 0x9008b6a763de75b7ull, .lo = 0xa6e3df5975cca9daull, .ex = -2, .sgn=0},
  {.hi = 0x9324ca6fe9a04b4eull, .lo = 0x899c4de737feec22ull, .ex = -2, .sgn=0},
  {.hi = 0x964083747309d113ull, .lo = 0xa89a11e07c1feull, .ex = -2, .sgn=0},
  {.hi = 0x995bdfca28b53a54ull, .lo = 0x49c4863de522b217ull, .ex = -2, .sgn=0},
  {.hi = 0x9c76dd866c689dccull, .lo = 0xe7bc08111d0bfca4ull, .ex = -2, .sgn=0},
  {.hi = 0x9f917abeda4498dfull, .lo = 0xf3ff913a4aadb85eull, .ex = -2, .sgn=0},
  {.hi = 0xa2abb58949f2ced7ull, .lo = 0xa5dbee6084ee1260ull, .ex = -2, .sgn=0},
  {.hi = 0xa5c58bfbcfd4436aull, .lo = 0x69fcb11e19f58619ull, .ex = -2, .sgn=0},
  {.hi = 0xa8defc2cbe2f8fccull, .lo = 0xcd12a1f6ab6b095ull, .ex = -2, .sgn=0},
  {.hi = 0xabf80432a65ef190ull, .lo = 0x8c95c4c91179176bull, .ex = -2, .sgn=0},
  {.hi = 0xaf10a22459fe32a6ull, .lo = 0x3feef3bb58b1f10dull, .ex = -2, .sgn=0},
  {.hi = 0xb228d418ec1869adull, .lo = 0x16031a34d4fc855dull, .ex = -2, .sgn=0},
  {.hi = 0xb5409827b25591f0ull, .lo = 0xcd73fb5d8d45d302ull, .ex = -2, .sgn=0},
  {.hi = 0xb857ec684627fa4cull, .lo = 0x187e26d290714d70ull, .ex = -2, .sgn=0},
  {.hi = 0xbb6ecef285f98a3aull, .lo = 0xbddd8a0365d6b1d3ull, .ex = -2, .sgn=0},
  {.hi = 0xbe853dde9658dc60ull, .lo = 0xdfe1b074e22fc666ull, .ex = -2, .sgn=0},
  {.hi = 0xc19b3744e3262dcdull, .lo = 0xad5a41de48f6b26full, .ex = -2, .sgn=0},
  {.hi = 0xc4b0b93e20c0213full, .lo = 0xdab4e426409b23a0ull, .ex = -2, .sgn=0},
  {.hi = 0xc7c5c1e34d3055b2ull, .lo = 0x5cc8c00e4fccd850ull, .ex = -2, .sgn=0},
  {.hi = 0xcada4f4db157cf77ull, .lo = 0xfa6171200ab2efc3ull, .ex = -2, .sgn=0},
  {.hi = 0xcdee5f96e21b332cull, .lo = 0x65a3132adfb7dfd5ull, .ex = -2, .sgn=0},
  {.hi = 0xd101f0d8c18ed1c1ull, .lo = 0xaadb580a1eba209full, .ex = -2, .sgn=0},
  {.hi = 0xd415012d802284f0ull, .lo = 0xdf4005ef6a64aa02ull, .ex = -2, .sgn=0},
  {.hi = 0xd7278eaf9dcd5b55ull, .lo = 0x1779df36d1cc8912ull, .ex = -2, .sgn=0},
  {.hi = 0xda399779eb391377ull, .lo = 0xcbabaeb97af8e8aaull, .ex = -2, .sgn=0},
  {.hi = 0xdd4b19a78aed6515ull, .lo = 0xece7f445cecf1e28ull, .ex = -2, .sgn=0},
  {.hi = 0xe05c1353f27b17e5ull, .lo = 0xebc61ade6ca83cdull, .ex = -2, .sgn=0},
  {.hi = 0xe36c829aeba6e720ull, .lo = 0x26a0eecdb4f16266ull, .ex = -2, .sgn=0},
  {.hi = 0xe67c659895943123ull, .lo = 0x82b0aecadf808123ull, .ex = -2, .sgn=0},
  {.hi = 0xe98bba6965ef725full, .lo = 0xb91caf23416e7e80ull, .ex = -2, .sgn=0},
  {.hi = 0xec9a7f2a2a188aebull, .lo = 0x7244ee20f591983bull, .ex = -2, .sgn=0},
  {.hi = 0xefa8b1f8084ccdfcull, .lo = 0x1050cdf22f34182full, .ex = -2, .sgn=0},
  {.hi = 0xf2b650f080d0da8dull, .lo = 0x587f3fa044e2d27dull, .ex = -2, .sgn=0},
  {.hi = 0xf5c35a316f1a3c80ull, .lo = 0x643720de93ba81bdull, .ex = -2, .sgn=0},
  {.hi = 0xf8cfcbd90af8d57aull, .lo = 0x4221dc4ba772598dull, .ex = -2, .sgn=0},
  {.hi = 0xfbdba405e9c00ccaull, .lo = 0xd24d3023da491920ull, .ex = -2, .sgn=0},
  {.hi = 0xfee6e0d6ff6fc5a4ull, .lo = 0x8b74fe2508ab8fc2ull, .ex = -2, .sgn=0},
  {.hi = 0x80f8c035cfee8d76ull, .lo = 0xfd958d68e8b49e6bull, .ex = -1, .sgn=0},
  {.hi = 0x827dc071bfed6ffaull, .lo = 0xfb4c92369f0cf008ull, .ex = -1, .sgn=0},
  {.hi = 0x8402702f5b30f2a9ull, .lo = 0xcb07b25a7b0372a7ull, .ex = -1, .sgn=0},
  {.hi = 0x8586ce7ededc809dull, .lo = 0x9d3dc689006896f4ull, .ex = -1, .sgn=0},
  {.hi = 0x870ada70ba4e6d49ull, .lo = 0x9d52755ece3f70ull, .ex = -1, .sgn=0},
  {.hi = 0x888e93158fb3bb04ull, .lo = 0x984156f553344306ull, .ex = -1, .sgn=0},
  {.hi = 0x8a11f77e349bc245ull, .lo = 0xa66d1d936c38c329ull, .ex = -1, .sgn=0},
  {.hi = 0x8b9506bbb28bb922ull, .lo = 0x575f33366be0afefull, .ex = -1, .sgn=0},
  {.hi = 0x8d17bfdf47921ac8ull, .lo = 0xcb590d74f64e77c9ull, .ex = -1, .sgn=0},
  {.hi = 0x8e9a21fa66d9ee8dull, .lo = 0xf2be3ecae62789d4ull, .ex = -1, .sgn=0},
  {.hi = 0x901c2c1eb93dee39ull, .lo = 0x632b9cff5cfee724ull, .ex = -1, .sgn=0},
  {.hi = 0x919ddd5e1ddb8b33ull, .lo = 0x609c464b3dd676ecull, .ex = -1, .sgn=0},
  {.hi = 0x931f34caaaa5d23aull, .lo = 0x6a1ff8bfe6396e28ull, .ex = -1, .sgn=0},
  {.hi = 0x94a03176acf82d45ull, .lo = 0xae4ba773da6bf754ull, .ex = -1, .sgn=0},
  {.hi = 0x9620d274aa290339ull, .lo = 0xe06a955a5b8e301dull, .ex = -1, .sgn=0},
  {.hi = 0x97a116d7601c3515ull, .lo = 0xfc8b7184b21f2d50ull, .ex = -1, .sgn=0},
  {.hi = 0x9920fdb1c5d5783dull, .lo = 0x9dd1eedf18a2e4dfull, .ex = -1, .sgn=0},
  {.hi = 0x9aa086170c0a8d86ull, .lo = 0x9ffa0d23f3c26c62ull, .ex = -1, .sgn=0},
  {.hi = 0x9c1faf1a9db554afull, .lo = 0xdab6b478577e7be5ull, .ex = -1, .sgn=0},
  {.hi = 0x9d9e77d020a5bbe6ull, .lo = 0xdb895384528d0d60ull, .ex = -1, .sgn=0},
  {.hi = 0x9f1cdf4b76138b02ull, .lo = 0x98dbd3555ebcdefeull, .ex = -1, .sgn=0},
  {.hi = 0xa09ae4a0bb300a19ull, .lo = 0x2f895f44a303cc0bull, .ex = -1, .sgn=0},
  {.hi = 0xa21886e449b78316ull, .lo = 0xd29d23a624acd00cull, .ex = -1, .sgn=0},
  {.hi = 0xa395c52ab8829dfcull, .lo = 0x2be036401ba87cc2ull, .ex = -1, .sgn=0},
  {.hi = 0xa5129e88dc17976aull, .lo = 0x82d9495ead5be348ull, .ex = -1, .sgn=0},
  {.hi = 0xa68f1213c73b5124ull, .lo = 0x17218792857f4c5aull, .ex = -1, .sgn=0},
  {.hi = 0xa80b1ee0cb823c27ull, .lo = 0x3269f4702b88324aull, .ex = -1, .sgn=0},
  {.hi = 0xa986c40579e11c0aull, .lo = 0x8e3bdf8085321556ull, .ex = -1, .sgn=0},
  {.hi = 0xab020097a33da341ull, .lo = 0xc1654b64a0081b46ull, .ex = -1, .sgn=0},
  {.hi = 0xac7cd3ad58fee7f0ull, .lo = 0x811f953984eff83eull, .ex = -1, .sgn=0},
  {.hi = 0xadf73c5ced9db0f3ull, .lo = 0x9a5318ac6fe94e4dull, .ex = -1, .sgn=0},
  {.hi = 0xaf7139bcf5349ac6ull, .lo = 0x9fe5f4ea48965e2cull, .ex = -1, .sgn=0},
  {.hi = 0xb0eacae4461013edull, .lo = 0x63c66682bae74898ull, .ex = -1, .sgn=0},
  {.hi = 0xb263eee9f93e3088ull, .lo = 0x695a5332090bb09bull, .ex = -1, .sgn=0},
  {.hi = 0xb3dca4e56b1e54bbull, .lo = 0x992d96e5021e3c37ull, .ex = -1, .sgn=0},
  {.hi = 0xb554ebee3bf0b58eull, .lo = 0x971f4da709ad4378ull, .ex = -1, .sgn=0},
  {.hi = 0xb6ccc31c5065afeeull, .lo = 0x35ebacd79f209137ull, .ex = -1, .sgn=0},
  {.hi = 0xb8442987d22cf576ull, .lo = 0x9cc3ef36746de3b8ull, .ex = -1, .sgn=0},
  {.hi = 0xb9bb1e4930848eadull, .lo = 0xcdb0531c4e58484bull, .ex = -1, .sgn=0},
  {.hi = 0xbb31a07920c7b256ull, .lo = 0x55b92083658bb897ull, .ex = -1, .sgn=0},
  {.hi = 0xbca7af309efd7182ull, .lo = 0xa4b0d21fc5036a5ull, .ex = -1, .sgn=0},
  {.hi = 0xbe1d4988ee67380cull, .lo = 0xd1f90f79f46c7e01ull, .ex = -1, .sgn=0},
  {.hi = 0xbf926e9b9a0f2127ull, .lo = 0x91a1b5eb79658c67ull, .ex = -1, .sgn=0},
  {.hi = 0xc1071d8275561f9bull, .lo = 0x721853f8e528a934ull, .ex = -1, .sgn=0},
  {.hi = 0xc27b55579c81f96dull, .lo = 0xcdc2bd470675104dull, .ex = -1, .sgn=0},
  {.hi = 0xc3ef1535754b168dull, .lo = 0x3122c2a59efddc37ull, .ex = -1, .sgn=0},
  {.hi = 0xc5625c36af6a222full, .lo = 0xf4ff2895ab6ebe89ull, .ex = -1, .sgn=0},
  {.hi = 0xc6d5297645257e8dull, .lo = 0x14d24739de27e2e9ull, .ex = -1, .sgn=0},
  {.hi = 0xc8477c0f7bde8a98ull, .lo = 0x4ce0246ad4fa74ull, .ex = -1, .sgn=0},
  {.hi = 0xc9b9531de49eb968ull, .lo = 0x4319e5ad5b0dcb84ull, .ex = -1, .sgn=0},
  {.hi = 0xcb2aadbd5ca47af5ull, .lo = 0xfaa3dfe675a65ee2ull, .ex = -1, .sgn=0},
  {.hi = 0xcc9b8b0a0deff5d4ull, .lo = 0x2e663b3c7555a6c3ull, .ex = -1, .sgn=0},
  {.hi = 0xce0bea206fcf9192ull, .lo = 0x3c540a9eec47af38ull, .ex = -1, .sgn=0},
  {.hi = 0xcf7bca1d476c516dull, .lo = 0xa81290bdbaad62e4ull, .ex = -1, .sgn=0},
  {.hi = 0xd0eb2a1da855fefdull, .lo = 0xb9302788604e88f1ull, .ex = -1, .sgn=0},
  {.hi = 0xd25a093ef50f2482ull, .lo = 0x721fc87ba1d42456ull, .ex = -1, .sgn=0},
  {.hi = 0xd3c8669edf98d680ull, .lo = 0x87967926fdcecec4ull, .ex = -1, .sgn=0},
  {.hi = 0xd536415b69fe4c54ull, .lo = 0x1df22346611c6b4bull, .ex = -1, .sgn=0},
  {.hi = 0xd6a39892e6e04764ull, .lo = 0x3090d44db12c418cull, .ex = -1, .sgn=0},
  {.hi = 0xd8106b63fa0048a0ull, .lo = 0xa573f2aa90434ba5ull, .ex = -1, .sgn=0},
  {.hi = 0xd97cb8ed98cb93f5ull, .lo = 0x2e349483e3fb2a6aull, .ex = -1, .sgn=0},
  {.hi = 0xdae8804f0ae6015bull, .lo = 0x362cb974182e3030ull, .ex = -1, .sgn=0},
  {.hi = 0xdc53c0a7eab49b35ull, .lo = 0x3ccca3982328ed8bull, .ex = -1, .sgn=0},
  {.hi = 0xddbe791825e8099eull, .lo = 0x1a5bd9269d408d7eull, .ex = -1, .sgn=0},
  {.hi = 0xdf28a8bffe06ca56ull, .lo = 0xcce2634be2bf54dfull, .ex = -1, .sgn=0},
  {.hi = 0xe0924ec008f734fdull, .lo = 0x8aa895d5bf3e84eaull, .ex = -1, .sgn=0},
  {.hi = 0xe1fb6a3931894b38ull, .lo = 0xf7a1f9bd9ba13b6bull, .ex = -1, .sgn=0},
  {.hi = 0xe363fa4cb8005482ull, .lo = 0x7b32c72e31824e51ull, .ex = -1, .sgn=0},
  {.hi = 0xe4cbfe1c329c453aull, .lo = 0xd40e9e6b989f89e5ull, .ex = -1, .sgn=0},
  {.hi = 0xe63374c98e22f0b4ull, .lo = 0x2872ce1bfc7ad1cdull, .ex = -1, .sgn=0},
  {.hi = 0xe79a5d770e6905dcull, .lo = 0xf1b65cc5fd780262ull, .ex = -1, .sgn=0},
  {.hi = 0xe900b7474edad637ull, .lo = 0x431626c10485bddaull, .ex = -1, .sgn=0},
  {.hi = 0xea66815d4304e6c8ull, .lo = 0xcc39cfcc29960b1ull, .ex = -1, .sgn=0},
  {.hi = 0xebcbbadc371c4aaaull, .lo = 0x1d90f780ae951140ull, .ex = -1, .sgn=0},
  {.hi = 0xed3062e7d086c6f0ull, .lo = 0xc71debc372b6f9d4ull, .ex = -1, .sgn=0},
  {.hi = 0xee9478a40e62bf86ull, .lo = 0x2a24164daec85ccbull, .ex = -1, .sgn=0},
  {.hi = 0xeff7fb354a0eecb1ull, .lo = 0x527233b40d3432bbull, .ex = -1, .sgn=0},
  {.hi = 0xf15ae9c037b1d8f0ull, .lo = 0x6c48e9e3420b0f1eull, .ex = -1, .sgn=0},
  {.hi = 0xf2bd4369e6c126d3ull, .lo = 0x7f232aee178c6323ull, .ex = -1, .sgn=0},
  {.hi = 0xf41f0757c2889e84ull, .lo = 0x3c7f10db458c337cull, .ex = -1, .sgn=0},
  {.hi = 0xf58034af92b102a7ull, .lo = 0x93fa6107c4327527ull, .ex = -1, .sgn=0},
  {.hi = 0xf6e0ca977bc6ac45ull, .lo = 0xe1079824233fef46ull, .ex = -1, .sgn=0},
  {.hi = 0xf840c835ffbfed66ull, .lo = 0xa9a56012067c570cull, .ex = -1, .sgn=0},
  {.hi = 0xf9a02cb1fe833a0dull, .lo = 0x8da894471de1a18ull, .ex = -1, .sgn=0},
  {.hi = 0xfafef732b66d1742ull, .lo = 0x343fbf4a7d42af3ull, .ex = -1, .sgn=0},
  {.hi = 0xfc5d26dfc4d5cfdaull, .lo = 0x27c07c911290b8d1ull, .ex = -1, .sgn=0},
  {.hi = 0xfdbabae12696eea4ull, .lo = 0x2377c3799c052faull, .ex = -1, .sgn=0},
  {.hi = 0xff17b25f38907dadull, .lo = 0xa9c6ba50490539full, .ex = -1, .sgn=0},
  {.hi = 0x803a06415c170525ull, .lo = 0x6f53873e2f1477ffull, .ex = 0, .sgn=0},
  {.hi = 0x80e7e43a61f5b6cbull, .lo = 0x5ca183dc973abc22ull, .ex = 0, .sgn=0},
  {.hi = 0x819572af6decac84ull, .lo = 0x9fba97fdf0c4d24cull, .ex = 0, .sgn=0},
  {.hi = 0x8242b1357110d372ull, .lo = 0x6fb2123fedfa6e22ull, .ex = 0, .sgn=0},
  {.hi = 0x82ef9f618dc5b70eull, .lo = 0x91a965931f1a200aull, .ex = 0, .sgn=0},
  {.hi = 0x839c3cc917ff6cb4ull, .lo = 0xbfd79717f2880abfull, .ex = 0, .sgn=0},
  {.hi = 0x8448890195846099ull, .lo = 0x246efcff30cb064aull, .ex = 0, .sgn=0},
  {.hi = 0x84f483a0be2f0403ull, .lo = 0x51917cac857fd5f5ull, .ex = 0, .sgn=0},
  {.hi = 0x85a02c3c7c2f5ca5ull, .lo = 0x327888fe4b62687bull, .ex = 0, .sgn=0},
  {.hi = 0x864b826aec4c74e5ull, .lo = 0x85043222c9bdd18dull, .ex = 0, .sgn=0},
  {.hi = 0x86f685c25e25acf5ull, .lo = 0x7e0b9b07548471a2ull, .ex = 0, .sgn=0},
  {.hi = 0x87a135d95473ec89ull, .lo = 0x4e091160e2430712ull, .ex = 0, .sgn=0},
  {.hi = 0x884b9246854ab50bull, .lo = 0x4f14c8afe4560291ull, .ex = 0, .sgn=0},
  {.hi = 0x88f59aa0da591421ull, .lo = 0xb892ca8361d8c84cull, .ex = 0, .sgn=0},
  {.hi = 0x899f4e7f712a765eull, .lo = 0xc88302a31afce54aull, .ex = 0, .sgn=0},
  {.hi = 0x8a48ad799b6759f3ull, .lo = 0x660558a02136130aull, .ex = 0, .sgn=0},
  {.hi = 0x8af1b726df15e13cull, .lo = 0x545f7d79ead8fa19ull, .ex = 0, .sgn=0},
  {.hi = 0x8b9a6b1ef6da4502ull, .lo = 0x21a6675f51580bc4ull, .ex = 0, .sgn=0},
  {.hi = 0x8c42c8f9d2372644ull, .lo = 0x101a5adbcb9ffb43ull, .ex = 0, .sgn=0},
  {.hi = 0x8cead04f95cdbf66ull, .lo = 0x4d49cbaf15aecd80ull, .ex = 0, .sgn=0},
  {.hi = 0x8d9280b89b9df49bull, .lo = 0xde2d43c6b67a7cbeull, .ex = 0, .sgn=0},
  {.hi = 0x8e39d9cd73464364ull, .lo = 0xbba4cfecbff54867ull, .ex = 0, .sgn=0},
  {.hi = 0x8ee0db26e24390f8ull, .lo = 0xaf0e2345f3bd24b4ull, .ex = 0, .sgn=0},
  {.hi = 0x8f87845de430d777ull, .lo = 0x9311a82459aa0f72ull, .ex = 0, .sgn=0},
  {.hi = 0x902dd50bab06b1b7ull, .lo = 0xb144016c7a30b39aull, .ex = 0, .sgn=0},
  {.hi = 0x90d3ccc99f5ac58bull, .lo = 0x9d1072e09b72292ull, .ex = 0, .sgn=0},
  {.hi = 0x91796b31609f0c54ull, .lo = 0x6714fe6925b78cc4ull, .ex = 0, .sgn=0},
  {.hi = 0x921eafdcc560f9c5ull, .lo = 0x33d0a284a8c954adull, .ex = 0, .sgn=0},
  {.hi = 0x92c39a65db88809dull, .lo = 0x1f8481e704e4a767ull, .ex = 0, .sgn=0},
  {.hi = 0x93682a66e896f544ull, .lo = 0xb17821911e71c16eull, .ex = 0, .sgn=0},
  {.hi = 0x940c5f7a69e5ce1cull, .lo = 0x1489a97671a42ull, .ex = 0, .sgn=0},
  {.hi = 0x94b0393b14e54156ull, .lo = 0xd6c7af02d5c16fd9ull, .ex = 0, .sgn=0},
  {.hi = 0x9553b743d75ac03full, .lo = 0xac0106650f4ef023ull, .ex = 0, .sgn=0},
  {.hi = 0x95f6d92fd79f4fbaull, .lo = 0xd9f8e1a446e973b9ull, .ex = 0, .sgn=0},
  {.hi = 0x96999e9a74ddbde3ull, .lo = 0xa7a7556c3b33abc1ull, .ex = 0, .sgn=0},
  {.hi = 0x973c071f4750b49cull, .lo = 0xc0a03934f0cce19bull, .ex = 0, .sgn=0},
  {.hi = 0x97de125a2080a8edull, .lo = 0xd243aa0843a2c144ull, .ex = 0, .sgn=0},
  {.hi = 0x987fbfe70b81a708ull, .lo = 0x19cec845ac87a5c6ull, .ex = 0, .sgn=0},
  {.hi = 0x99210f624d30facbull, .lo = 0xc4b992a37fb9b9bdull, .ex = 0, .sgn=0},
  {.hi = 0x99c200686472b4a8ull, .lo = 0x1ab42d43235757b6ull, .ex = 0, .sgn=0},
  {.hi = 0x9a6292960a6f0ab0ull, .lo = 0x7e92c655656e6b85ull, .ex = 0, .sgn=0},
  {.hi = 0x9b02c58832cf95c0ull, .lo = 0x698b94f50326a043ull, .ex = 0, .sgn=0},
  {.hi = 0x9ba298dc0bfc6a88ull, .lo = 0x9a5614e8ffbeac6full, .ex = 0, .sgn=0},
  {.hi = 0x9c420c2eff590e5full, .lo = 0xc7fd954194e6d8aaull, .ex = 0, .sgn=0},
  {.hi = 0x9ce11f1eb18147b1ull, .lo = 0x3e93627de8fd5779ull, .ex = 0, .sgn=0},
  {.hi = 0x9d7fd1490285c9e3ull, .lo = 0xe25e39549638ae68ull, .ex = 0, .sgn=0},
  {.hi = 0x9e1e224c0e28bc94ull, .lo = 0x2cad377d5c9c35d8ull, .ex = 0, .sgn=0},
  {.hi = 0x9ebc11c62c1a1dfbull, .lo = 0xcc141e10c6460c8bull, .ex = 0, .sgn=0},
  {.hi = 0x9f599f55f0340061ull, .lo = 0xa88d5f46834bbf8dull, .ex = 0, .sgn=0},
  {.hi = 0x9ff6ca9a2ab6a26dull, .lo = 0x22cc118a0c118aa0ull, .ex = 0, .sgn=0},
  {.hi = 0xa0939331e8846237ull, .lo = 0x7cec6df5bea167cfull, .ex = 0, .sgn=0},
  {.hi = 0xa12ff8bc735d8af6ull, .lo = 0x71acea2819360c35ull, .ex = 0, .sgn=0},
  {.hi = 0xa1cbfad9521bfd1bull, .lo = 0x166c36e7bb3c402full, .ex = 0, .sgn=0},
  {.hi = 0xa267992848eeb0c0ull, .lo = 0x3b5167ee359a234eull, .ex = 0, .sgn=0},
  {.hi = 0xa302d34959951243ull, .lo = 0x9443372e20d4377cull, .ex = 0, .sgn=0},
  {.hi = 0xa39da8dcc39a38e5ull, .lo = 0xca9a8a720d4c69cull, .ex = 0, .sgn=0},
  {.hi = 0xa4381983048ff747ull, .lo = 0xbf623cf5301a2ddeull, .ex = 0, .sgn=0},
  {.hi = 0xa4d224dcd849c5b0ull, .lo = 0x23d251cc8d7975ccull, .ex = 0, .sgn=0},
  {.hi = 0xa56bca8b391785dbull, .lo = 0x189d39ffe11aaa2bull, .ex = 0, .sgn=0},
  {.hi = 0xa6050a2f60002049ull, .lo = 0x8c33ebf3aa8501fbull, .ex = 0, .sgn=0},
  {.hi = 0xa69de36ac4fbfadcull, .lo = 0x9b3ad6e4022183d9ull, .ex = 0, .sgn=0},
  {.hi = 0xa73655df1f2f489eull, .lo = 0x149f6e75993468a3ull, .ex = 0, .sgn=0},
  {.hi = 0xa7ce612e65243291ull, .lo = 0x6b2a39f856a69781ull, .ex = 0, .sgn=0},
  {.hi = 0xa86604facd04d969ull, .lo = 0x3463a2c2e6e9cc55ull, .ex = 0, .sgn=0},
  {.hi = 0xa8fd40e6ccd52ffdull, .lo = 0x6cc14c4f53e2e82dull, .ex = 0, .sgn=0},
  {.hi = 0xa99414951aacae5eull, .lo = 0xd147625fda929af8ull, .ex = 0, .sgn=0},
  {.hi = 0xaa2a7fa8acefdd63ull, .lo = 0xb714ee81b53b4b9dull, .ex = 0, .sgn=0},
  {.hi = 0xaac081c4ba89ba8aull, .lo = 0xe1b3dfc4dbda9bfdull, .ex = 0, .sgn=0},
  {.hi = 0xab561a8cbb24f410ull, .lo = 0xf17cee69b0d2ecdeull, .ex = 0, .sgn=0},
  {.hi = 0xabeb49a46764fd15ull, .lo = 0x1becda8089c1a94cull, .ex = 0, .sgn=0},
  {.hi = 0xac800eafb91ef9a9ull, .lo = 0xf86ba0dde982fb59ull, .ex = 0, .sgn=0},
  {.hi = 0xad146952eb9282afull, .lo = 0x44bf16268608db96ull, .ex = 0, .sgn=0},
  {.hi = 0xada859327ba24151ull, .lo = 0x9d30d4cfeb04f1fbull, .ex = 0, .sgn=0},
  {.hi = 0xae3bddf3280c620dull, .lo = 0x3d53817865422565ull, .ex = 0, .sgn=0},
  {.hi = 0xaecef739f1a2df10ull, .lo = 0xf74d099042e8f326ull, .ex = 0, .sgn=0},
  {.hi = 0xaf61a4ac1b83a1deull, .lo = 0xa89a9b8f726b95bfull, .ex = 0, .sgn=0},
  {.hi = 0xaff3e5ef2b507c06ull, .lo = 0x8c679e67fc462d51ull, .ex = 0, .sgn=0},
  {.hi = 0xb085baa8e966f6daull, .lo = 0xe4cad00d5c94bcd2ull, .ex = 0, .sgn=0},
  {.hi = 0xb117227f6117f9f9ull, .lo = 0x8d8be132d576e614ull, .ex = 0, .sgn=0},
  {.hi = 0xb1a81d18e0df4889ull, .lo = 0x24784f32c3e3e5bdull, .ex = 0, .sgn=0},
  {.hi = 0xb238aa1bfa9ad507ull, .lo = 0x8cc7d4bd05ffd5aeull, .ex = 0, .sgn=0},
  {.hi = 0xb2c8c92f83c1eb87ull, .lo = 0xac9f7ebbc469ef59ull, .ex = 0, .sgn=0},
  {.hi = 0xb35879fa959c323cull, .lo = 0x5d6635109164f740ull, .ex = 0, .sgn=0},
  {.hi = 0xb3e7bc248d78802eull, .lo = 0xa156468ef6c18c60ull, .ex = 0, .sgn=0},
  {.hi = 0xb4768f550ce389fdull, .lo = 0x4a85350f69018c55ull, .ex = 0, .sgn=0},
};

/* Table containing 128-bit approximations of cos2pi(i/2^11) for 0 <= i < 256
   (to nearest).
   Each entry is to be interpreted as (hi/2^64+lo/2^128)*2^ex*(-1)*sgn.
   Generated with computeC() from sin.sage. */
static const dint64_t sc_C[256] = {
  {.hi = 0x8000000000000000ull, .lo = 0x0, .ex = 1, .sgn=0},
  {.hi = 0xffffb10b10e80e95ull, .lo = 0x3031437d7eccb9dfull, .ex = 0, .sgn=0},
  {.hi = 0xfffec42c7454926bull, .lo = 0x38e310779edfec68ull, .ex = 0, .sgn=0},
  {.hi = 0xfffd3964bc6275baull, .lo = 0x69fff9ae0dedb047ull, .ex = 0, .sgn=0},
  {.hi = 0xfffb10b4dc96dabbull, .lo = 0xb47903f7a19f8ee2ull, .ex = 0, .sgn=0},
  {.hi = 0xfff84a1e29de8571ull, .lo = 0x8cc193c5d508e13full, .ex = 0, .sgn=0},
  {.hi = 0xfff4e5a25a8d095bull, .lo = 0x43366df666fd54ffull, .ex = 0, .sgn=0},
  {.hi = 0xfff0e343865bbb13ull, .lo = 0x5428ed0647c9e5d1ull, .ex = 0, .sgn=0},
  {.hi = 0xffec4304266865d9ull, .lo = 0x5657552366961732ull, .ex = 0, .sgn=0},
  {.hi = 0xffe704e71533c508ull, .lo = 0x53aa9423bb0adc21ull, .ex = 0, .sgn=0},
  {.hi = 0xffe128ef8e9fc17aull, .lo = 0x7d209f32d42d864eull, .ex = 0, .sgn=0},
  {.hi = 0xffdaaf212fed72dbull, .lo = 0x4fd8f038449ec436ull, .ex = 0, .sgn=0},
  {.hi = 0xffd3977ff7bae4e9ull, .lo = 0x664649b4d541b9c5ull, .ex = 0, .sgn=0},
  {.hi = 0xffcbe2104600a0a9ull, .lo = 0x5595ca3f421ae09cull, .ex = 0, .sgn=0},
  {.hi = 0xffc38ed6dc0ef98bull, .lo = 0x1c676208aa3be545ull, .ex = 0, .sgn=0},
  {.hi = 0xffba9dd8dc8b1e83ull, .lo = 0xccfed60a91097c48ull, .ex = 0, .sgn=0},
  {.hi = 0xffb10f1bcb6bef1dull, .lo = 0x421e8edaaf59453eull, .ex = 0, .sgn=0},
  {.hi = 0xffa6e2a58df6947dull, .lo = 0xd2c665c2da3e7844ull, .ex = 0, .sgn=0},
  {.hi = 0xff9c187c6abade6aull, .lo = 0x1e1862cca089938bull, .ex = 0, .sgn=0},
  {.hi = 0xff90b0a7098f6443ull, .lo = 0x2dabd3195a05710full, .ex = 0, .sgn=0},
  {.hi = 0xff84ab2c738d6a03ull, .lo = 0x519c314973ccae6bull, .ex = 0, .sgn=0},
  {.hi = 0xff780814130c893cull, .lo = 0x3ea4f30adda3016full, .ex = 0, .sgn=0},
  {.hi = 0xff6ac765b39e1e19ull, .lo = 0x1b9d5851979f28fbull, .ex = 0, .sgn=0},
  {.hi = 0xff5ce92982087867ull, .lo = 0x50a7bb6a6ee3b0f1ull, .ex = 0, .sgn=0},
  {.hi = 0xff4e6d680c41d0a9ull, .lo = 0xf668633f1ab858aull, .ex = 0, .sgn=0},
  {.hi = 0xff3f542a416b0134ull, .lo = 0xb085c1828f69296aull, .ex = 0, .sgn=0},
  {.hi = 0xff2f9d7971ca0364ull, .lo = 0x27e31939e2eec09cull, .ex = 0, .sgn=0},
  {.hi = 0xff1f495f4ec430d7ull, .lo = 0xf5971326a3540ea9ull, .ex = 0, .sgn=0},
  {.hi = 0xff0e57e5ead848d1ull, .lo = 0x1f1901544271c3f8ull, .ex = 0, .sgn=0},
  {.hi = 0xfefcc917b99839a5ull, .lo = 0xe0abd3a9b64df725ull, .ex = 0, .sgn=0},
  {.hi = 0xfeea9cff8fa2ae54ull, .lo = 0xec34413e87ef2740ull, .ex = 0, .sgn=0},
  {.hi = 0xfed7d3a8a29c603bull, .lo = 0x2f88b949a72ff96cull, .ex = 0, .sgn=0},
  {.hi = 0xfec46d1e89292cf0ull, .lo = 0x41390efdc726e9efull, .ex = 0, .sgn=0},
  {.hi = 0xfeb0696d3ae4f04dull, .lo = 0xb7b6cc53c3abc817ull, .ex = 0, .sgn=0},
  {.hi = 0xfe9bc8a1105c22a5ull, .lo = 0xd3af6ee4f2101c20ull, .ex = 0, .sgn=0},
  {.hi = 0xfe868ac6c3043b2eull, .lo = 0xb4f70c910505e10ull, .ex = 0, .sgn=0},
  {.hi = 0xfe70afeb6d33d6a2ull, .lo = 0x2907cf2b3f6feac2ull, .ex = 0, .sgn=0},
  {.hi = 0xfe5a381c8a1aa224ull, .lo = 0xd54faa364b7da8f6ull, .ex = 0, .sgn=0},
  {.hi = 0xfe432367f5b90a62ull, .lo = 0x87b8875373a818a4ull, .ex = 0, .sgn=0},
  {.hi = 0xfe2b71dbecd7aefcull, .lo = 0x8598c2c429caf7ull, .ex = 0, .sgn=0},
  {.hi = 0xfe1323870cfe9a3dull, .lo = 0x90cd1d959db674efull, .ex = 0, .sgn=0},
  {.hi = 0xfdfa3878546c3d28ull, .lo = 0x9bfe5c51e91cbdcdull, .ex = 0, .sgn=0},
  {.hi = 0xfde0b0bf220c2fd4ull, .lo = 0xe276d247626a23fdull, .ex = 0, .sgn=0},
  {.hi = 0xfdc68c6b356db62full, .lo = 0x499ddb331d19539dull, .ex = 0, .sgn=0},
  {.hi = 0xfdabcb8caeba091bull, .lo = 0xfac7397cc07a6470ull, .ex = 0, .sgn=0},
  {.hi = 0xfd906e340eaa6401ull, .lo = 0xd6e270740a186977ull, .ex = 0, .sgn=0},
  {.hi = 0xfd747472367dd6c5ull, .lo = 0x61beb8cd2696fc78ull, .ex = 0, .sgn=0},
  {.hi = 0xfd57de5867eedc39ull, .lo = 0x6c696582f346fd91ull, .ex = 0, .sgn=0},
  {.hi = 0xfd3aabf84528b50bull, .lo = 0xeae6bd951c1dabbeull, .ex = 0, .sgn=0},
  {.hi = 0xfd1cdd63d0bc8735ull, .lo = 0x863b87258f11ad7eull, .ex = 0, .sgn=0},
  {.hi = 0xfcfe72ad6d9641f2ull, .lo = 0xa06fab9f9d106709ull, .ex = 0, .sgn=0},
  {.hi = 0xfcdf6be7def1464cull, .lo = 0xa4e064308f4999f4ull, .ex = 0, .sgn=0},
  {.hi = 0xfcbfc926484cd43aull, .lo = 0xa3e22b4d38917e73ull, .ex = 0, .sgn=0},
  {.hi = 0xfc9f8a7c2d603c60ull, .lo = 0x5d582cac7cb4391cull, .ex = 0, .sgn=0},
  {.hi = 0xfc7eaffd720ed673ull, .lo = 0x2880268f2e62955ull, .ex = 0, .sgn=0},
  {.hi = 0xfc5d39be5a5bbc4bull, .lo = 0x1c0d254b6c8da4bdull, .ex = 0, .sgn=0},
  {.hi = 0xfc3b27d38a5d49abull, .lo = 0x256778ffcb5c1769ull, .ex = 0, .sgn=0},
  {.hi = 0xfc187a52063060c2ull, .lo = 0x9433b49289417ea2ull, .ex = 0, .sgn=0},
  {.hi = 0xfbf5314f31eb7375ull, .lo = 0x25aafd7fdba12c5full, .ex = 0, .sgn=0},
  {.hi = 0xfbd14ce0d191516eull, .lo = 0x7190c94899dff1b8ull, .ex = 0, .sgn=0},
  {.hi = 0xfbaccd1d0903bb09ull, .lo = 0xe63ae8632b84473cull, .ex = 0, .sgn=0},
  {.hi = 0xfb87b21a5bf5b917ull, .lo = 0x75df66f0ec3dd459ull, .ex = 0, .sgn=0},
  {.hi = 0xfb61fbefadddb985ull, .lo = 0x61ce9d5ef5a81487ull, .ex = 0, .sgn=0},
  {.hi = 0xfb3baab441e770f7ull, .lo = 0xb4b54683879c9c17ull, .ex = 0, .sgn=0},
  {.hi = 0xfb14be7fbae58156ull, .lo = 0x2172a361fd2a722full, .ex = 0, .sgn=0},
  {.hi = 0xfaed376a1b42e559ull, .lo = 0x2079880c450348acull, .ex = 0, .sgn=0},
  {.hi = 0xfac5158bc4f4211full, .lo = 0x4a188aa367f90ab1ull, .ex = 0, .sgn=0},
  {.hi = 0xfa9c58fd796837d4ull, .lo = 0x10655ecd5cc771d8ull, .ex = 0, .sgn=0},
  {.hi = 0xfa7301d859796671ull, .lo = 0x1fe196a53fb5b237ull, .ex = 0, .sgn=0},
  {.hi = 0xfa491035e55da3a3ull, .lo = 0xd24377c77a591e24ull, .ex = 0, .sgn=0},
  {.hi = 0xfa1e842ffc96e4e0ull, .lo = 0x431c393c7f62da65ull, .ex = 0, .sgn=0},
  {.hi = 0xf9f35de0dde328abull, .lo = 0xba5dbf4510eddc8full, .ex = 0, .sgn=0},
  {.hi = 0xf9c79d63272c4628ull, .lo = 0x4504ae08d19b2980ull, .ex = 0, .sgn=0},
  {.hi = 0xf99b42d1d57781ebull, .lo = 0x78685d850f80ecdcull, .ex = 0, .sgn=0},
  {.hi = 0xf96e4e4844d4e82aull, .lo = 0x80e8c17bf80e8f02ull, .ex = 0, .sgn=0},
  {.hi = 0xf940bfe2304e6c45ull, .lo = 0xc0e2a1352ed7f292ull, .ex = 0, .sgn=0},
  {.hi = 0xf91297bbb1d6cdbeull, .lo = 0x68fc6e4d6a920bd2ull, .ex = 0, .sgn=0},
  {.hi = 0xf8e3d5f1423842a0ull, .lo = 0x9701914c7f8fbcd7ull, .ex = 0, .sgn=0},
  {.hi = 0xf8b47a9fb902e76cull, .lo = 0xac9f07f54ff5bc14ull, .ex = 0, .sgn=0},
  {.hi = 0xf88485e44c7af48aull, .lo = 0xb36a9dfaadafc1e1ull, .ex = 0, .sgn=0},
  {.hi = 0xf853f7dc9186b952ull, .lo = 0xc7adc6b4988891bbull, .ex = 0, .sgn=0},
  {.hi = 0xf822d0a67b9c5cb5ull, .lo = 0xa776175bd284fe05ull, .ex = 0, .sgn=0},
  {.hi = 0xf7f110605caf6390ull, .lo = 0xa76f7efc19aed41cull, .ex = 0, .sgn=0},
  {.hi = 0xf7beb728e51dfcb8ull, .lo = 0x730785813f78aa1eull, .ex = 0, .sgn=0},
  {.hi = 0xf78bc51f239e12c6ull, .lo = 0x214cffcee9dd33caull, .ex = 0, .sgn=0},
  {.hi = 0xf7583a62852a23b2ull, .lo = 0x4becad887680c197ull, .ex = 0, .sgn=0},
  {.hi = 0xf7241712d4edde49ull, .lo = 0xf99107e50d631330ull, .ex = 0, .sgn=0},
  {.hi = 0xf6ef5b503c328589ull, .lo = 0x50ca117eb18beed7ull, .ex = 0, .sgn=0},
  {.hi = 0xf6ba073b424b19e8ull, .lo = 0x2c791f59cc1ffc23ull, .ex = 0, .sgn=0},
  {.hi = 0xf6841af4cc8048a4ull, .lo = 0xce8c455197cdf8a7ull, .ex = 0, .sgn=0},
  {.hi = 0xf64d969e1dfc2119ull, .lo = 0x119d358de0493956ull, .ex = 0, .sgn=0},
  {.hi = 0xf6167a58d7b59026ull, .lo = 0x9dc7e5954c5a8f24ull, .ex = 0, .sgn=0},
  {.hi = 0xf5dec646f85ba1c6ull, .lo = 0xc8c615e72768d6b5ull, .ex = 0, .sgn=0},
  {.hi = 0xf5a67a8adc4088caull, .lo = 0xed0dd4bf62edd13full, .ex = 0, .sgn=0},
  {.hi = 0xf56d97473d446cdaull, .lo = 0x275a2bbb2bab6c8aull, .ex = 0, .sgn=0},
  {.hi = 0xf5341c9f32bffeb9ull, .lo = 0x8da64484aaa0febcull, .ex = 0, .sgn=0},
  {.hi = 0xf4fa0ab6316ed2ecull, .lo = 0x163c5c7f03b718c5ull, .ex = 0, .sgn=0},
  {.hi = 0xf4bf61b00b5982b7ull, .lo = 0x890ac4aafa6a37bfull, .ex = 0, .sgn=0},
  {.hi = 0xf48421b0efbf939bull, .lo = 0xf8f9d3b87d11fd52ull, .ex = 0, .sgn=0},
  {.hi = 0xf4484add6b01254bull, .lo = 0x667e06866c07c369ull, .ex = 0, .sgn=0},
  {.hi = 0xf40bdd5a6688662full, .lo = 0x5019794a1f5896e5ull, .ex = 0, .sgn=0},
  {.hi = 0xf3ced94d28b2ce8aull, .lo = 0x18ef535a7ffa7a3dull, .ex = 0, .sgn=0},
  {.hi = 0xf3913edb54ba2242ull, .lo = 0x50f29b4b49f31c37ull, .ex = 0, .sgn=0},
  {.hi = 0xf3530e2aea9d3966ull, .lo = 0xd981acdcf6bc3e4ull, .ex = 0, .sgn=0},
  {.hi = 0xf314476247088f74ull, .lo = 0xa5486bdc455d56a2ull, .ex = 0, .sgn=0},
  {.hi = 0xf2d4eaa8233e997dull, .lo = 0x431be53f92ece9e6ull, .ex = 0, .sgn=0},
  {.hi = 0xf294f82394ffe320ull, .lo = 0xebadcdbf915e8f6cull, .ex = 0, .sgn=0},
  {.hi = 0xf2546ffc0e72f286ull, .lo = 0xaf0eed81e8c51e55ull, .ex = 0, .sgn=0},
  {.hi = 0xf21352595e0bf350ull, .lo = 0xe7112e89103cc0c7ull, .ex = 0, .sgn=0},
  {.hi = 0xf1d19f63ae7428a2ull, .lo = 0x844e6a35ddc2b713ull, .ex = 0, .sgn=0},
  {.hi = 0xf18f574386712643ull, .lo = 0x8f6bac72988088b0ull, .ex = 0, .sgn=0},
  {.hi = 0xf14c7a21c8cbd0f4ull, .lo = 0x2730081c758fb42bull, .ex = 0, .sgn=0},
  {.hi = 0xf1090827b43725fdull, .lo = 0x67127db35b287316ull, .ex = 0, .sgn=0},
  {.hi = 0xf0c5017ee336ca0full, .lo = 0xc4e557b119ef3185ull, .ex = 0, .sgn=0},
  {.hi = 0xf08066514c055f7eull, .lo = 0x973ea9903ed5125full, .ex = 0, .sgn=0},
  {.hi = 0xf03b36c9407aa3e8ull, .lo = 0x992d39ec5c561d28ull, .ex = 0, .sgn=0},
  {.hi = 0xeff573116df1555dull, .lo = 0x62aef7b55319d1d4ull, .ex = 0, .sgn=0},
  {.hi = 0xefaf1b54dd2cdf0full, .lo = 0xf03a18a5e16ab641ull, .ex = 0, .sgn=0},
  {.hi = 0xef682fbef23ecda6ull, .lo = 0x767c0e8ad33bc085ull, .ex = 0, .sgn=0},
  {.hi = 0xef20b07b6c6c0b37ull, .lo = 0xe2398bf0eeb28cdeull, .ex = 0, .sgn=0},
  {.hi = 0xeed89db66611e307ull, .lo = 0x86f8c20fb664b01bull, .ex = 0, .sgn=0},
  {.hi = 0xee8ff79c548acd0full, .lo = 0xa1d2c3d018a9279full, .ex = 0, .sgn=0},
  {.hi = 0xee46be5a0813016bull, .lo = 0x7872773830d368beull, .ex = 0, .sgn=0},
  {.hi = 0xedfcf21cabacd3b1ull, .lo = 0xfee6a1eebfa13b4aull, .ex = 0, .sgn=0},
  {.hi = 0xedb29311c504d652ull, .lo = 0x11815196b9fbf5dfull, .ex = 0, .sgn=0},
  {.hi = 0xed67a1673455c601ull, .lo = 0x7289102076a125e5ull, .ex = 0, .sgn=0},
  {.hi = 0xed1c1d4b344c3d4full, .lo = 0xddffe98c4f8aa031ull, .ex = 0, .sgn=0},
  {.hi = 0xecd006ec59ea306full, .lo = 0xa8392eb238578ab0ull, .ex = 0, .sgn=0},
  {.hi = 0xec835e79946a3145ull, .lo = 0x7e610231ac1d6181ull, .ex = 0, .sgn=0},
  {.hi = 0xec3624222d227bd1ull, .lo = 0x278047ae3dd0889ull, .ex = 0, .sgn=0},
  {.hi = 0xebe85815c767cb00ull, .lo = 0x1e99ccb9adc62ca6ull, .ex = 0, .sgn=0},
  {.hi = 0xeb99fa84606ff5ffull, .lo = 0xdae311e656e0661ull, .ex = 0, .sgn=0},
  {.hi = 0xeb4b0b9e4f345617ull, .lo = 0x39e39c6c2ab3655dull, .ex = 0, .sgn=0},
  {.hi = 0xeafb8b944453f52full, .lo = 0x3383bbb5156bf1d7ull, .ex = 0, .sgn=0},
  {.hi = 0xeaab7a9749f584feull, .lo = 0x24db98ad3a0647a1ull, .ex = 0, .sgn=0},
  {.hi = 0xea5ad8d8c3a91f05ull, .lo = 0x4a0ca5ea449b1c83ull, .ex = 0, .sgn=0},
  {.hi = 0xea09a68a6e49cd62ull, .lo = 0x15ad45b4a1b5e823ull, .ex = 0, .sgn=0},
  {.hi = 0xe9b7e3de5fdedc8bull, .lo = 0xcd24d4bd1056c826ull, .ex = 0, .sgn=0},
  {.hi = 0xe9659107077cf60full, .lo = 0x89a92b199adfbafaull, .ex = 0, .sgn=0},
  {.hi = 0xe912ae372d27045dull, .lo = 0xacb1c26a06e5ae02ull, .ex = 0, .sgn=0},
  {.hi = 0xe8bf3ba1f1aedfbbull, .lo = 0xf8972affb3d98e1full, .ex = 0, .sgn=0},
  {.hi = 0xe86b397ace95c46full, .lo = 0x9fec1e78c4376186ull, .ex = 0, .sgn=0},
  {.hi = 0xe816a7f595ec9232ull, .lo = 0xbfe8378abfb87b6full, .ex = 0, .sgn=0},
  {.hi = 0xe7c187467233d508ull, .lo = 0xdbfb0fe56c6f80feull, .ex = 0, .sgn=0},
  {.hi = 0xe76bd7a1e63b9786ull, .lo = 0x125129529d48a92full, .ex = 0, .sgn=0},
  {.hi = 0xe715993ccd02fe9cull, .lo = 0xe2ba81b9ce96e02eull, .ex = 0, .sgn=0},
  {.hi = 0xe6becc4c5997af06ull, .lo = 0x82fcedb4c6434d76ull, .ex = 0, .sgn=0},
  {.hi = 0xe667710616f4fc59ull, .lo = 0xdd2a3e32c3859960ull, .ex = 0, .sgn=0},
  {.hi = 0xe60f879fe7e2e1e5ull, .lo = 0x7613b68f6ab03130ull, .ex = 0, .sgn=0},
  {.hi = 0xe5b7105006d4c560ull, .lo = 0x9b695cd67c93bd79ull, .ex = 0, .sgn=0},
  {.hi = 0xe55e0b4d05c80388ull, .lo = 0x5a7c210a3a15e7eaull, .ex = 0, .sgn=0},
  {.hi = 0xe50478cdce2246bcull, .lo = 0xe1f5a58c80292554ull, .ex = 0, .sgn=0},
  {.hi = 0xe4aa5909a08fa7b4ull, .lo = 0x122785ae67f5515dull, .ex = 0, .sgn=0},
  {.hi = 0xe44fac3814e09856ull, .lo = 0x20d63b5b9e3cd6acull, .ex = 0, .sgn=0},
  {.hi = 0xe3f4729119e798d9ull, .lo = 0x56992551ae074e99ull, .ex = 0, .sgn=0},
  {.hi = 0xe398ac4cf556b732ull, .lo = 0xd1197dc12c63176ull, .ex = 0, .sgn=0},
  {.hi = 0xe33c59a4439cd8ecull, .lo = 0x36563e2ffad8351aull, .ex = 0, .sgn=0},
  {.hi = 0xe2df7acff7c2cf83ull, .lo = 0xd6fe4dd22e60a4a2ull, .ex = 0, .sgn=0},
  {.hi = 0xe28210095b483751ull, .lo = 0xfd39138aa2d508edull, .ex = 0, .sgn=0},
  {.hi = 0xe224198a0e002123ull, .lo = 0xe0521df01a1be6f5ull, .ex = 0, .sgn=0},
  {.hi = 0xe1c5978c05ed8691ull, .lo = 0xf4e8a8372f8c5810ull, .ex = 0, .sgn=0},
  {.hi = 0xe1668a498f1f892cull, .lo = 0xe2f9d4600f4d0325ull, .ex = 0, .sgn=0},
  {.hi = 0xe106f1fd4b8d7c96ull, .lo = 0x6ba8a9d9ba877899ull, .ex = 0, .sgn=0},
  {.hi = 0xe0a6cee232f2bb9cull, .lo = 0x6d6c98fe79817946ull, .ex = 0, .sgn=0},
  {.hi = 0xe046213392aa486cull, .lo = 0x55ff6038a5197367ull, .ex = 0, .sgn=0},
  {.hi = 0xdfe4e92d0d8a37f5ull, .lo = 0x720588ff6547d884ull, .ex = 0, .sgn=0},
  {.hi = 0xdf83270a9bbee890ull, .lo = 0xab01350f013d78ddull, .ex = 0, .sgn=0},
  {.hi = 0xdf20db088aa60404ull, .lo = 0x64a58b2f103485ddull, .ex = 0, .sgn=0},
  {.hi = 0xdebe05637ca94cfbull, .lo = 0x4b19aa71fec3ae6dull, .ex = 0, .sgn=0},
  {.hi = 0xde5aa65869193805ull, .lo = 0x4248f15548f69caull, .ex = 0, .sgn=0},
  {.hi = 0xddf6be249c075037ull, .lo = 0xd597b10a01676659ull, .ex = 0, .sgn=0},
  {.hi = 0xdd924d05b620678aull, .lo = 0x739c45b982193b5eull, .ex = 0, .sgn=0},
  {.hi = 0xdd2d5339ac8692fdull, .lo = 0x49c6e0ea76cbcaacull, .ex = 0, .sgn=0},
  {.hi = 0xdcc7d0fec8aaf2aaull, .lo = 0xb2069fd0b482b4e8ull, .ex = 0, .sgn=0},
  {.hi = 0xdc61c693a82745d5ull, .lo = 0xaca8017e375b64e5ull, .ex = 0, .sgn=0},
  {.hi = 0xdbfb34373c974b0eull, .lo = 0xccb7fd40d543f4a1ull, .ex = 0, .sgn=0},
  {.hi = 0xdb941a28cb71ec87ull, .lo = 0x2c19b63253da43fcull, .ex = 0, .sgn=0},
  {.hi = 0xdb2c78a7ede238a9ull, .lo = 0x5a98479cbef2ecbcull, .ex = 0, .sgn=0},
  {.hi = 0xdac44ff490a02710ull, .lo = 0x5b267c1bcff0ab62ull, .ex = 0, .sgn=0},
  {.hi = 0xda5ba04ef3c929f4ull, .lo = 0xe257bde73d83dc1aull, .ex = 0, .sgn=0},
  {.hi = 0xd9f269f7aab88c29ull, .lo = 0x28e81dcb6dab91acull, .ex = 0, .sgn=0},
  {.hi = 0xd988ad2f9bdf9bbbull, .lo = 0xc4e4dc69fc2fff6full, .ex = 0, .sgn=0},
  {.hi = 0xd91e6a38009da15aull, .lo = 0x1bb35ad6d2e74b67ull, .ex = 0, .sgn=0},
  {.hi = 0xd8b3a1526517a48bull, .lo = 0x1ed1a8ff78f1b632ull, .ex = 0, .sgn=0},
  {.hi = 0xd84852c0a80ffcdbull, .lo = 0x24b9fe00663574a4ull, .ex = 0, .sgn=0},
  {.hi = 0xd7dc7ec4fabdb011ull, .lo = 0xced12d2899b803dbull, .ex = 0, .sgn=0},
  {.hi = 0xd77025a1e0a39d8bull, .lo = 0xcb78e80e67ba1b8ull, .ex = 0, .sgn=0},
  {.hi = 0xd703479a2f6776ccull, .lo = 0x6cb3bfd65b38562bull, .ex = 0, .sgn=0},
  {.hi = 0xd695e4f10ea88570ull, .lo = 0x83f082b570611d7ull, .ex = 0, .sgn=0},
  {.hi = 0xd627fde9f7d63e7eull, .lo = 0x7afbefc05e9f7d99ull, .ex = 0, .sgn=0},
  {.hi = 0xd5b992c8b606a351ull, .lo = 0x7190b755535d4f18ull, .ex = 0, .sgn=0},
  {.hi = 0xd54aa3d165cc7018ull, .lo = 0x7d00ae97abaa4096ull, .ex = 0, .sgn=0},
  {.hi = 0xd4db3148750d1819ull, .lo = 0xf630e8b6dac83e69ull, .ex = 0, .sgn=0},
  {.hi = 0xd46b3b72a2d68fc9ull, .lo = 0xdc4663a3168698d2ull, .ex = 0, .sgn=0},
  {.hi = 0xd3fac294ff34e4d0ull, .lo = 0xb77d4f6bd0ee8591ull, .ex = 0, .sgn=0},
  {.hi = 0xd389c6f4eb07a41cull, .lo = 0xa8faac741a6394dcull, .ex = 0, .sgn=0},
  {.hi = 0xd31848d817d70e16ull, .lo = 0xeeeaddb72f00e0ddull, .ex = 0, .sgn=0},
  {.hi = 0xd2a6488487a91918ull, .lo = 0x4300fd1c1ce507e5ull, .ex = 0, .sgn=0},
  {.hi = 0xd233c6408cd64236ull, .lo = 0x981ba7e42537275full, .ex = 0, .sgn=0},
  {.hi = 0xd1c0c252c9de2c86ull, .lo = 0xda7485a5aeffeb4cull, .ex = 0, .sgn=0},
  {.hi = 0xd14d3d02313c0eedull, .lo = 0x744fea20e8abef92ull, .ex = 0, .sgn=0},
  {.hi = 0xd0d93696053af098ull, .lo = 0x77a18eb13d2ecde5ull, .ex = 0, .sgn=0},
  {.hi = 0xd064af55d7c9b43eull, .lo = 0x6b8a685f6cb61c21ull, .ex = 0, .sgn=0},
  {.hi = 0xcfefa7898a4ef23cull, .lo = 0xdaf200dd81212d10ull, .ex = 0, .sgn=0},
  {.hi = 0xcf7a1f794d7ca1b1ull, .lo = 0xdfcb60445c1bf973ull, .ex = 0, .sgn=0},
  {.hi = 0xcf04176da12390acull, .lo = 0x4d27090f10c454eull, .ex = 0, .sgn=0},
  {.hi = 0xce8d8faf5406ab8bull, .lo = 0xf5babff66def7892ull, .ex = 0, .sgn=0},
  {.hi = 0xce16888783ae13b3ull, .lo = 0x93e391861a034684ull, .ex = 0, .sgn=0},
  {.hi = 0xcd9f023f9c3a059eull, .lo = 0x23af31db7179a4aaull, .ex = 0, .sgn=0},
  {.hi = 0xcd26fd2158358e7dull, .lo = 0x649474e36b8db9d3ull, .ex = 0, .sgn=0},
  {.hi = 0xccae7976c0691177ull, .lo = 0x83e907fbd7aaf0b0ull, .ex = 0, .sgn=0},
  {.hi = 0xcc35778a2bac9ca1ull, .lo = 0xf839ce18e08bfb50ull, .ex = 0, .sgn=0},
  {.hi = 0xcbbbf7a63eba0dd5ull, .lo = 0x70cbb7f3343451beull, .ex = 0, .sgn=0},
  {.hi = 0xcb41fa15ebff0777ull, .lo = 0x2293661be51140abull, .ex = 0, .sgn=0},
  {.hi = 0xcac77f24736eb553ull, .lo = 0xd9944be1631846d8ull, .ex = 0, .sgn=0},
  {.hi = 0xca4c871d625361a9ull, .lo = 0x5328edeb3e6784deull, .ex = 0, .sgn=0},
  {.hi = 0xc9d1124c931fda7aull, .lo = 0x8335241be1693225ull, .ex = 0, .sgn=0},
  {.hi = 0xc95520fe2d40a74bull, .lo = 0x83b0e96e1249c2b0ull, .ex = 0, .sgn=0},
  {.hi = 0xc8d8b37ea4ed0f62ull, .lo = 0xb562c00b34ee771ull, .ex = 0, .sgn=0},
  {.hi = 0xc85bca1abaf7f0a7ull, .lo = 0x65862939b83382e0ull, .ex = 0, .sgn=0},
  {.hi = 0xc7de651f7ca06749ull, .lo = 0x2b31bc86877fd2cull, .ex = 0, .sgn=0},
  {.hi = 0xc76084da43624634ull, .lo = 0xd5c149509e9059f1ull, .ex = 0, .sgn=0},
  {.hi = 0xc6e22998b4c6608eull, .lo = 0xcfe6c1b1a6b4e2a4ull, .ex = 0, .sgn=0},
  {.hi = 0xc66353a8c232a43cull, .lo = 0xe993503baf5afb41ull, .ex = 0, .sgn=0},
  {.hi = 0xc5e40358a8ba05a7ull, .lo = 0x43da25d99267326bull, .ex = 0, .sgn=0},
  {.hi = 0xc56438f6f0ec3ccaull, .lo = 0xab4906075507e74ull, .ex = 0, .sgn=0},
  {.hi = 0xc4e3f4d26ea553b6ull, .lo = 0xdd40950cf1ed92faull, .ex = 0, .sgn=0},
  {.hi = 0xc463373a40dd06a3ull, .lo = 0x9dd768f30ca8e85cull, .ex = 0, .sgn=0},
  {.hi = 0xc3e2007dd175f5a4ull, .lo = 0xa87e78136665cdb2ull, .ex = 0, .sgn=0},
  {.hi = 0xc36050ecd50ca830ull, .lo = 0x8ac9e1386e4cbabbull, .ex = 0, .sgn=0},
  {.hi = 0xc2de28d74ac6628bull, .lo = 0x74c8f010d986a9e0ull, .ex = 0, .sgn=0},
  {.hi = 0xc25b888d7c1fcd38ull, .lo = 0xb7041e9bc8c18b0dull, .ex = 0, .sgn=0},
  {.hi = 0xc1d8705ffcbb6e90ull, .lo = 0xbdf0715cb8b20bd7ull, .ex = 0, .sgn=0},
  {.hi = 0xc154e09faa2ff69aull, .lo = 0x17858573216e0a22ull, .ex = 0, .sgn=0},
  {.hi = 0xc0d0d99dabd65d44ull, .lo = 0x2bda5328933c854aull, .ex = 0, .sgn=0},
  {.hi = 0xc04c5bab7297d322ull, .lo = 0x6dd06968e0ed1957ull, .ex = 0, .sgn=0},
  {.hi = 0xbfc7671ab8bb84c6ull, .lo = 0xe4e62d86dd136e78ull, .ex = 0, .sgn=0},
  {.hi = 0xbf41fc3d81b430dbull, .lo = 0xd46655d6b012455ull, .ex = 0, .sgn=0},
  {.hi = 0xbebc1b6619ed9116ull, .lo = 0x2715ef03f8543355ull, .ex = 0, .sgn=0},
  {.hi = 0xbe35c4e716999630ull, .lo = 0x29d7f7b67d43b177ull, .ex = 0, .sgn=0},
  {.hi = 0xbdaef913557d76f0ull, .lo = 0xac85320f528d6d5dull, .ex = 0, .sgn=0},
  {.hi = 0xbd27b83dfcbe9279ull, .lo = 0x2ea36923d5d8e213ull, .ex = 0, .sgn=0},
  {.hi = 0xbca002ba7aaf25eaull, .lo = 0x4a48496734be336dull, .ex = 0, .sgn=0},
  {.hi = 0xbc17d8dc859ad583ull, .lo = 0x727c405ffc73af56ull, .ex = 0, .sgn=0},
  {.hi = 0xbb8f3af81b93095cull, .lo = 0xfce8d84068e825b6ull, .ex = 0, .sgn=0},
  {.hi = 0xbb062961823b1ddcull, .lo = 0x5120e35e1c1a250cull, .ex = 0, .sgn=0},
  {.hi = 0xba7ca46d46946802ull, .lo = 0x33201477347447d8ull, .ex = 0, .sgn=0},
  {.hi = 0xb9f2ac703cca0db3ull, .lo = 0x39db32d014440024ull, .ex = 0, .sgn=0},
  {.hi = 0xb96841bf7ffcb21aull, .lo = 0x9de1e3b22b8bf4dbull, .ex = 0, .sgn=0},
  {.hi = 0xb8dd64b0720df647ull, .lo = 0xa726f4f0828585c9ull, .ex = 0, .sgn=0},
  {.hi = 0xb8521598bb6bce26ull, .lo = 0x1c041d1ea5fb3fdbull, .ex = 0, .sgn=0},
  {.hi = 0xb7c654ce4adba9f2ull, .lo = 0x2e7a35723f3ed035ull, .ex = 0, .sgn=0},
  {.hi = 0xb73a22a755457448ull, .lo = 0x7f86f63bb23f496aull, .ex = 0, .sgn=0},
  {.hi = 0xb6ad7f7a557e64f2ull, .lo = 0xeb2d28ef943dc88cull, .ex = 0, .sgn=0},
  {.hi = 0xb6206b9e0c13a892ull, .lo = 0xea7c015f12b987f7ull, .ex = 0, .sgn=0},
  {.hi = 0xb592e7697f14dd4aull, .lo = 0x737dd2824b608d13ull, .ex = 0, .sgn=0},
};

/* The following is a degree-7 polynomial with odd coefficients
   approximating sin2pi(x) for -2^-24 < x < 2^-11+2^-24
   with relative error 2^-77.306.
   Generated with sin_fast.sollya. */
static const double sc_PSfast[] = {
  0x1.921fb54442d18p+2, 0x1.1a62645446203p-52, // degree 1 (h+l)
  -0x1.4abbce625be53p5,                        // degree 3
  0x1.466bc678d8d63p6,                         // degree 5
  -0x1.331554ca19669p6,                        // degree 7
};

/* The following is a degree-6 polynomial with even coefficients
   approximating cos2pi(x) for -2^-24 < x < 2^-11+2^-24
   with relative error 2^-75.188.
   Generated with cos_fast.sollya. */
static const double sc_PCfast[] = {
  0x1p+0, -0x1.923015cp-77,                    // degree 0
  -0x1.3bd3cc9be45dep4,                        // degree 2
  0x1.03c1f080ad892p6,                         // degree 4
  -0x1.55a5c590f9e6ap6,                        // degree 6
};

/* The following is a degree-11 polynomial with odd coefficients
   approximating sin2pi(x) for 0 <= x < 2^-11 with relative error 2^-127.75.
   Generated with sin_accurate.sollya. */
static const dint64_t sc_PS[] = {
  {.hi = 0xc90fdaa22168c234ull, .lo = 0xc4c6628b80dc1cd1ull, .ex = 3, .sgn=0}, // 1
  {.hi = 0xa55de7312df295f5ull, .lo = 0x5dc72f712aa57db4ull, .ex = 6, .sgn=1}, // 3
  {.hi = 0xa335e33bad570e92ull, .lo = 0x3f33be0021aa54d2ull, .ex = 7, .sgn=0}, // 5
  {.hi = 0x9969667315ec2d9dull, .lo = 0xe59d6ab8509a2025ull, .ex = 7, .sgn=1}, // 7
  {.hi = 0xa83c1a43bf1c6485ull, .lo = 0x7d5f8f76fa7d74edull, .ex = 6, .sgn=0}, // 9
  {.hi = 0xf16ab2898eae62f9ull, .lo = 0xa7f0339113b8b3c5ull, .ex = 4, .sgn=1}, // 11
};

/* The following is a degree-10 polynomial with even coefficients
   approximating cos2pi(x) for 0 <= x < 2^-11 with relative error 2^-137.246.
   Generated with cos_accurate.sollya. */
static const dint64_t sc_PC[] = {
  {.hi = 0x8000000000000000ull, .lo = 0x0, .ex = 1, .sgn=0}, // degree 0
  {.hi = 0x9de9e64df22ef2d2ull, .lo = 0x56e26cd9808c1949ull, .ex = 5, .sgn=1}, // 2
  {.hi = 0x81e0f840dad61d9aull, .lo = 0x9980f00630cb655eull, .ex = 7, .sgn=0}, // 4
  {.hi = 0xaae9e3f1e5ffcfe2ull, .lo = 0xa508509534006249ull, .ex = 7, .sgn=1}, // 6
  {.hi = 0xf0fa83448dd1e094ull, .lo = 0xe0603ce7044eebaull, .ex = 6, .sgn=0},  // 8
  {.hi = 0xd368f6f4207cfe49ull, .lo = 0xec63157807ebffaull, .ex = 5, .sgn=1},  // 10
};

/* Table generated with ./buildSC 15 using accompanying buildSC.c.
   For each i, 0 <= i < 256, xi=i/2^11+SC[i][0], with
   SC[i][1] and SC[i][2] approximating sin2pi(xi) and cos2pi(xi)
   respectively, both with 53+15 bits of accuracy. */
static const double sc_SC[256][3] = {
   {0x0p+0, 0x0p+0, 0x1p+0}, /* 0 */
   {-0x1.c0f6cp-35, 0x1.921f892b900fep-9, 0x1.ffff621623fap-1}, /* 1 */
   {-0x1.9c7935ep-35, 0x1.921f0ea27ce01p-8, 0x1.fffd8858eca2ep-1}, /* 2 */
   {-0x1.d14d1acp-34, 0x1.2d96af779b0bbp-7, 0x1.fffa72c986392p-1}, /* 3 */
   {-0x1.dba8f6a8p-33, 0x1.921d1ce2d0a1cp-7, 0x1.fff62169dddaap-1}, /* 4 */
   {0x1.a6b7cdfp-32, 0x1.f6a29bdb7377p-7, 0x1.fff0943c02419p-1}, /* 5 */
   {0x1.b49618dp-33, 0x1.2d936d1506f3dp-6, 0x1.ffe9cb44829cp-1}, /* 6 */
   {-0x1.398d6fcp-35, 0x1.5fd4d1e21de6dp-6, 0x1.ffe1c687174b1p-1}, /* 7 */
   {-0x1.e9e9a8c8p-31, 0x1.9215597791e0ap-6, 0x1.ffd886097afcfp-1}, /* 8 */
   {-0x1.34e844cp-32, 0x1.c454f2e9480c7p-6, 0x1.ffce09ce95933p-1}, /* 9 */
   {-0x1.989a8a4p-32, 0x1.f693709b94f92p-6, 0x1.ffc251dfbac0cp-1}, /* 10 */
   {0x1.04a9b99p-30, 0x1.146860e69a571p-5, 0x1.ffb55e40a5c43p-1}, /* 11 */
   {-0x1.56947cp-36, 0x1.2d865748774adp-5, 0x1.ffa72efff95d1p-1}, /* 12 */
   {-0x1.c348768p-35, 0x1.46a396d34121ap-5, 0x1.ff97c420a8451p-1}, /* 13 */
   {0x1.9e80552p-32, 0x1.5fc00e6e4c65cp-5, 0x1.ff871dacd8761p-1}, /* 14 */
   {0x1.3f11d74p-34, 0x1.78dbaa97099ebp-5, 0x1.ff753bb18af95p-1}, /* 15 */
   {0x1.c039af4p-33, 0x1.91f65fc0abc0ap-5, 0x1.ff621e370ca7ap-1}, /* 16 */
   {0x1.53e1f8p-35, 0x1.ab101bf74ac2ep-5, 0x1.ff4dc54b00181p-1}, /* 17 */
   {0x1.114a649p-29, 0x1.c428d7de920e9p-5, 0x1.ff3830f2e9043p-1}, /* 18 */
   {0x1.adf0ef4p-31, 0x1.dd40723a3cdfbp-5, 0x1.ff21614b9d9adp-1}, /* 19 */
   {-0x1.d21f5918p-30, 0x1.f656e1e9e59cdp-5, 0x1.ff09565e83d77p-1}, /* 20 */
   {-0x1.4f54d708p-30, 0x1.07b612d6be078p-4, 0x1.fef0102c634e3p-1}, /* 21 */
   {-0x1.1efec9ap-30, 0x1.1440118ba7bdp-4, 0x1.fed58ecf342dap-1}, /* 22 */
   {0x1.cc17ba88p-29, 0x1.20c96cf0a7eedp-4, 0x1.feb9d24646fa6p-1}, /* 23 */
   {0x1.121dbe4p-33, 0x1.2d5209628edfp-4, 0x1.fe9cdacf99cffp-1}, /* 24 */
   {-0x1.9ecf61p-34, 0x1.39d9f103bf7f7p-4, 0x1.fe7ea854e6b08p-1}, /* 25 */
   {-0x1.04ede8ep-31, 0x1.466116c629e5cp-4, 0x1.fe5f3af4ee201p-1}, /* 26 */
   {-0x1.1821cecp-31, 0x1.52e773c9920c7p-4, 0x1.fe3e92c0e4108p-1}, /* 27 */
   {0x1.cdec726p-31, 0x1.5f6d02131f0b2p-4, 0x1.fe1cafc7f1a24p-1}, /* 28 */
   {-0x1.edece4dp-31, 0x1.6bf1b2653648cp-4, 0x1.fdf99233c230cp-1}, /* 29 */
   {-0x1.2aa4d1cp-31, 0x1.787585bc45f0fp-4, 0x1.fdd53a01d11d9p-1}, /* 30 */
   {0x1.d461592p-32, 0x1.84f871e32cf68p-4, 0x1.fdafa74f16482p-1}, /* 31 */
   {0x1.f0cbd728p-29, 0x1.917a71d3d2956p-4, 0x1.fd88da29f302ep-1}, /* 32 */
   {-0x1.583247p-30, 0x1.9dfb6c9865b06p-4, 0x1.fd60d2e14a6b1p-1}, /* 33 */
   {-0x1.2e81bf4p-30, 0x1.aa7b706bfdbbap-4, 0x1.fd3791484ff5p-1}, /* 34 */
   {-0x1.13941418p-28, 0x1.b6fa680a05c27p-4, 0x1.fd0d15a4b8471p-1}, /* 35 */
   {0x1.71098ffp-30, 0x1.c3785eba12b42p-4, 0x1.fce15fceddccfp-1}, /* 36 */
   {-0x1.c3519e8p-32, 0x1.cff53302f059p-4, 0x1.fcb4703b969e1p-1}, /* 37 */
   {0x1.2f522a5p-27, 0x1.dc70fb84af16ep-4, 0x1.fc8646987fc1dp-1}, /* 38 */
   {-0x1.ae9bed8p-33, 0x1.e8eb7f8a589e2p-4, 0x1.fc56e3b91ca3ap-1}, /* 39 */
   {0x1.f8868b2p-30, 0x1.f564e87d2330fp-4, 0x1.fc264701f9a09p-1}, /* 40 */
   {-0x1.b07985f8p-29, 0x1.00ee8835051f4p-3, 0x1.fbf47105f7439p-1}, /* 41 */
   {0x1.cbdaa94p-30, 0x1.072a05e1d4d8ep-3, 0x1.fbc16172a9e36p-1}, /* 42 */
   {0x1.37c5b908p-28, 0x1.0d64df9619f0dp-3, 0x1.fb8d18b635327p-1}, /* 43 */
   {-0x1.068b5fc8p-28, 0x1.139f09bc617f5p-3, 0x1.fb5797351da85p-1}, /* 44 */
   {-0x1.8ea66818p-29, 0x1.19d8919fa4ec8p-3, 0x1.fb20dc7da8affp-1}, /* 45 */
   {0x1.6278ceb8p-28, 0x1.2011719d50b87p-3, 0x1.fae8e8bd4427fp-1}, /* 46 */
   {-0x1.096df84p-29, 0x1.264993433763ap-3, 0x1.faafbcbfca356p-1}, /* 47 */
   {0x1.9b2534fp-29, 0x1.2c810967bbf7p-3, 0x1.fa7557d8d987ep-1}, /* 48 */
   {0x1.215b4ep-34, 0x1.32b7bfa25c91bp-3, 0x1.fa39bac71954bp-1}, /* 49 */
   {-0x1.94db891p-30, 0x1.38edb9d29b39dp-3, 0x1.f9fce56700a6dp-1}, /* 50 */
   {0x1.7727f7b8p-29, 0x1.3f22f7c3cce3ap-3, 0x1.f9bed7b8c8d8cp-1}, /* 51 */
   {-0x1.0cb33038p-29, 0x1.45576971dd53p-3, 0x1.f97f925d53c83p-1}, /* 52 */
   {-0x1.9071106p-31, 0x1.4b8b175c71e22p-3, 0x1.f93f14feb8022p-1}, /* 53 */
   {0x1.62741e78p-29, 0x1.51bdfa7ea30d5p-3, 0x1.f8fd5fe3efac8p-1}, /* 54 */
   {0x1.f8e16d0cp-28, 0x1.57f00e80e6e12p-3, 0x1.f8ba733a1ceb1p-1}, /* 55 */
   {-0x1.76acbcap-31, 0x1.5e2143b7bc1c2p-3, 0x1.f8764fad5e9bfp-1}, /* 56 */
   {-0x1.0a0f73ap-30, 0x1.6451a76411746p-3, 0x1.f830f4ad232d8p-1}, /* 57 */
   {0x1.ca11d1bcp-28, 0x1.6a8135d7bd143p-3, 0x1.f7ea625eb5af7p-1}, /* 58 */
   {-0x1.02f23628p-29, 0x1.70afd74071191p-3, 0x1.f7a299d3f182ap-1}, /* 59 */
   {0x1.b34dcb8p-29, 0x1.76dda08544b5cp-3, 0x1.f7599a1ac7ecdp-1}, /* 60 */
   {0x1.161ff4p-32, 0x1.7d0a7bf2d4abap-3, 0x1.f70f64322da74p-1}, /* 61 */
   {-0x1.c49b8b4p-31, 0x1.83366ddb3de23p-3, 0x1.f6c3f7e7c2707p-1}, /* 62 */
   {0x1.21da851p-29, 0x1.8961743b1429p-3, 0x1.f6775552a6ba2p-1}, /* 63 */
   {0x1.ac63edap-30, 0x1.8f8b851098588p-3, 0x1.f6297cef0cdd6p-1}, /* 64 */
   {0x1.27ef489cp-27, 0x1.95b4a5b9f2cebp-3, 0x1.f5da6e7820551p-1}, /* 65 */
   {0x1.ae8937p-30, 0x1.9bdcc07900146p-3, 0x1.f58a2b0689c82p-1}, /* 66 */
   {0x1.eb48c7ep-29, 0x1.a203e4a4f950ep-3, 0x1.f538b1d392049p-1}, /* 67 */
   {-0x1.bfd282fp-29, 0x1.a829ffaad0d79p-3, 0x1.f4e603d51f1aap-1}, /* 68 */
   {0x1.7ccf638p-29, 0x1.ae4f1fa80e1b5p-3, 0x1.f492204c5ef9ep-1}, /* 69 */
   {-0x1.2435c578p-28, 0x1.b4732b72ebc86p-3, 0x1.f43d0890e1e72p-1}, /* 70 */
   {0x1.0293fecp-30, 0x1.ba9634155f866p-3, 0x1.f3e6bbb6c2ea4p-1}, /* 71 */
   {-0x1.7bb1f92p-29, 0x1.c0b82461f65ep-3, 0x1.f38f3ae6f9afcp-1}, /* 72 */
   {0x1.27aaebcp-29, 0x1.c6d906faacf65p-3, 0x1.f3368589e17a2p-1}, /* 73 */
   {-0x1.2e2bcd5p-27, 0x1.ccf8c3f74a6c9p-3, 0x1.f2dc9cfb5fa74p-1}, /* 74 */
   {-0x1.6f070acp-30, 0x1.d31773ba218a8p-3, 0x1.f2817fd4d045bp-1}, /* 75 */
   {0x1.469adfcp-29, 0x1.d935004779e57p-3, 0x1.f2252f59c122dp-1}, /* 76 */
   {0x1.4f51c18p-32, 0x1.df5164301377ap-3, 0x1.f1c7abdeaa3efp-1}, /* 77 */
   {0x1.78e44dap-29, 0x1.e56ca4202807cp-3, 0x1.f168f51c5d5d5p-1}, /* 78 */
   {0x1.49bb5f8p-32, 0x1.eb86b4a1b7e9bp-3, 0x1.f1090bc4b68p-1}, /* 79 */
   {-0x1.67ba541p-28, 0x1.f19f9369d5e93p-3, 0x1.f0a7effdc937fp-1}, /* 80 */
   {0x1.c0cab95p-29, 0x1.f7b74ab7219d2p-3, 0x1.f045a1219e594p-1}, /* 81 */
   {-0x1.2b77e32p-30, 0x1.fdcdc0ca3288dp-3, 0x1.efe220cf5c751p-1}, /* 82 */
   {-0x1.e0d8cbp-33, 0x1.01f18054c8362p-2, 0x1.ef7d6e54c347dp-1}, /* 83 */
   {-0x1.ecd5b9cp-29, 0x1.04fb7f6d35d68p-2, 0x1.ef178a6f9a987p-1}, /* 84 */
   {0x1.eb24de5p-29, 0x1.0804e1d369ff2p-2, 0x1.eeb074934fdfp-1}, /* 85 */
   {0x1.4a897c4p-30, 0x1.0b0d9d7b0d042p-2, 0x1.ee482e14bcdep-1}, /* 86 */
   {0x1.336c376p-30, 0x1.0e15b555e7becp-2, 0x1.eddeb6908ca8cp-1}, /* 87 */
   {-0x1.3952d9p-31, 0x1.111d25efd48b8p-2, 0x1.ed740e7eb8dd6p-1}, /* 88 */
   {0x1.fc2a5d4p-31, 0x1.1423ef5c7e1bdp-2, 0x1.ed0835dc24e89p-1}, /* 89 */
   {0x1.a88ed37p-29, 0x1.172a0eb8361dap-2, 0x1.ec9b2d0ec8288p-1}, /* 90 */
   {-0x1.8ca4cb94p-27, 0x1.1a2f7b10b6d7p-2, 0x1.ec2cf55d6117cp-1}, /* 91 */
   {0x1.0144524p-27, 0x1.1d3446fd0cd3fp-2, 0x1.ebbd8c1d62f96p-1}, /* 92 */
   {-0x1.abf810cp-28, 0x1.203855b85f89ap-2, 0x1.eb4cf57454132p-1}, /* 93 */
   {0x1.5d4c5d58p-28, 0x1.233bbcca40561p-2, 0x1.eadb2e40746cap-1}, /* 94 */
   {-0x1.a1b0c58p-29, 0x1.263e685b1d714p-2, 0x1.ea68396d87754p-1}, /* 95 */
   {-0x1.77c8dacp-29, 0x1.294061d2eb611p-2, 0x1.e9f41597393c8p-1}, /* 96 */
   {0x1.915540ep-30, 0x1.2c41a580014cfp-2, 0x1.e97ec348fb87fp-1}, /* 97 */
   {-0x1.abb6d9bp-28, 0x1.2f422b2d0990cp-2, 0x1.e90843c55b996p-1}, /* 98 */
   {-0x1.b8ee5d58p-28, 0x1.3241f8cea2836p-2, 0x1.e890962268c49p-1}, /* 99 */
   {-0x1.1cd29828p-28, 0x1.35410a8396266p-2, 0x1.e817baf85c094p-1}, /* 100 */
   {-0x1.e216afp-32, 0x1.383f5e08283e2p-2, 0x1.e79db2a188b0ap-1}, /* 101 */
   {-0x1.24afc3p-31, 0x1.3b3cef6993c0bp-2, 0x1.e7227dbf82004p-1}, /* 102 */
   {-0x1.aa1657cp-31, 0x1.3e39be4767224p-2, 0x1.e6a61c62d5274p-1}, /* 103 */
   {-0x1.c5b65fap-30, 0x1.4135c898485bbp-2, 0x1.e6288ee07fea5p-1}, /* 104 */
   {0x1.23e8978p-32, 0x1.44310de3c284bp-2, 0x1.e5a9d54bbd26cp-1}, /* 105 */
   {-0x1.2b1d77ap-29, 0x1.472b8976d498dp-2, 0x1.e529f06cb187dp-1}, /* 106 */
   {-0x1.daaa348p-31, 0x1.4a253cb97efd1p-2, 0x1.e4a8e007231a2p-1}, /* 107 */
   {-0x1.322f5708p-28, 0x1.4d1e2260c3422p-2, 0x1.e426a500f6e33p-1}, /* 108 */
   {0x1.64758e8p-29, 0x1.50163eca0b337p-2, 0x1.e3a33e996b722p-1}, /* 109 */
   {0x1.12486278p-28, 0x1.530d89a17e007p-2, 0x1.e31eae3fb917bp-1}, /* 110 */
   {-0x1.6c3416ccp-27, 0x1.5603fcf8cd8a3p-2, 0x1.e298f502a579bp-1}, /* 111 */
   {0x1.ab481ffp-29, 0x1.58f9a896aa209p-2, 0x1.e2121016e14fcp-1}, /* 112 */
   {-0x1.6eb838bp-29, 0x1.5bee77aaf890bp-2, 0x1.e18a032eb4df5p-1}, /* 113 */
   {-0x1.d159b8p-32, 0x1.5ee2734efeef5p-2, 0x1.e100ccaa6bd78p-1}, /* 114 */
   {-0x1.a42e4ap-34, 0x1.61d595bedeabcp-2, 0x1.e0766d944915ep-1}, /* 115 */
   {-0x1.43d0dcp-30, 0x1.64c7dd5cc0cd1p-2, 0x1.dfeae63903034p-1}, /* 116 */
   {-0x1.8c7bdb7p-27, 0x1.67b9453ca2122p-2, 0x1.df5e378482eaep-1}, /* 117 */
   {0x1.1c0ead6p-30, 0x1.6aa9d844c980ap-2, 0x1.ded05f6a23a52p-1}, /* 118 */
   {0x1.7d526p-31, 0x1.6d99867e90d92p-2, 0x1.de4160e97b2e2p-1}, /* 119 */
   {0x1.924e0368p-28, 0x1.7088555d3c816p-2, 0x1.ddb13afb14e37p-1}, /* 120 */
   {-0x1.74b7c3ep-30, 0x1.73763c09fba09p-2, 0x1.dd1fef5335416p-1}, /* 121 */
   {-0x1.7943adp-30, 0x1.766340685c982p-2, 0x1.dc8d7ccf2567ap-1}, /* 122 */
   {0x1.79dd614p-29, 0x1.794f5f7522b88p-2, 0x1.dbf9e402aa5c3p-1}, /* 123 */
   {0x1.7b64f32p-30, 0x1.7c3a939c32d81p-2, 0x1.db652607e0db1p-1}, /* 124 */
   {-0x1.2bea5ce8p-28, 0x1.7f24db825141cp-2, 0x1.dacf43268b5bp-1}, /* 125 */
   {0x1.733c024p-30, 0x1.820e3b8bf15ap-2, 0x1.da383a7aed887p-1}, /* 126 */
   {-0x1.eac0fc94p-27, 0x1.84f6a51d077b3p-2, 0x1.d9a00efd84537p-1}, /* 127 */
   {0x1.aca37338p-27, 0x1.87de2f4704f98p-2, 0x1.d906bbf17f4dap-1}, /* 128 */
   {-0x1.910c4fp-30, 0x1.8ac4b7dc0d986p-2, 0x1.d86c4862b5d6ep-1}, /* 129 */
   {-0x1.33bb86p-31, 0x1.8daa52b4dc041p-2, 0x1.d7d0b0374a559p-1}, /* 130 */
   {-0x1.69e1507p-27, 0x1.908ef408ad22p-2, 0x1.d733f5e71c3bcp-1}, /* 131 */
   {0x1.cffacf08p-27, 0x1.9372ab7784d36p-2, 0x1.d696161d786c9p-1}, /* 132 */
   {-0x1.8629d9fp-26, 0x1.965552b0849abp-2, 0x1.d5f7190eeae23p-1}, /* 133 */
   {0x1.415p-30, 0x1.99371687c64f3p-2, 0x1.d556f5155d9ddp-1}, /* 134 */
   {-0x1.bd37aad8p-27, 0x1.9c17cf40715cbp-2, 0x1.d4b5b2caf8386p-1}, /* 135 */
   {0x1.d02cde7p-26, 0x1.9ef79ea4d995dp-2, 0x1.d4134ac5eb246p-1}, /* 136 */
   {-0x1.10547acp-30, 0x1.a1d653d9adf5ep-2, 0x1.d36fc7d291602p-1}, /* 137 */
   {-0x1.01a1a228p-27, 0x1.a4b40f9c0120bp-2, 0x1.d2cb22b45236bp-1}, /* 138 */
   {0x1.3ce2bacp-29, 0x1.a790ce2056b9ap-2, 0x1.d2255c3ae11a5p-1}, /* 139 */
   {-0x1.ccb4a6p-32, 0x1.aa6c828db4ea8p-2, 0x1.d17e774d4e3e2p-1}, /* 140 */
   {0x1.5db4bp-29, 0x1.ad47321f29847p-2, 0x1.d0d672bc0b122p-1}, /* 141 */
   {0x1.32f6a6ep-29, 0x1.b020d7a285e23p-2, 0x1.d02d4fb84d334p-1}, /* 142 */
   {0x1.cf8e39bcp-26, 0x1.b2f97c27f7494p-2, 0x1.cf830c2248c5ep-1}, /* 143 */
   {0x1.8927bbp-30, 0x1.b5d10129a750ap-2, 0x1.ced7af22cb105p-1}, /* 144 */
   {-0x1.3dec3c1p-28, 0x1.b8a77f8d0bbc5p-2, 0x1.ce2b32e50d6cdp-1}, /* 145 */
   {-0x1.26ba536p-28, 0x1.bb7cf08f0290dp-2, 0x1.cd7d98fcf3b1ep-1}, /* 146 */
   {0x1.23c568ep-29, 0x1.be51524e3aa53p-2, 0x1.cccee1da3d56ep-1}, /* 147 */
   {-0x1.f3b3afp-29, 0x1.c1249c1f5f2f6p-2, 0x1.cc1f0f95e1e24p-1}, /* 148 */
   {-0x1.1286a47p-28, 0x1.c3f6d2ef7054bp-2, 0x1.cb6e20ff37e81p-1}, /* 149 */
   {0x1.641214ep-29, 0x1.c6c7f594003d9p-2, 0x1.cabc165bf1b6p-1}, /* 150 */
   {0x1.0cda7c9p-27, 0x1.c997ff2bffccbp-2, 0x1.ca08f0dee434cp-1}, /* 151 */
   {-0x1.5557ac9p-28, 0x1.cc66e7b42e8f1p-2, 0x1.c954b28bca62ep-1}, /* 152 */
   {0x1.555eb62p-28, 0x1.cf34bccc567a1p-2, 0x1.c89f57f6e20f3p-1}, /* 153 */
   {-0x1.4e0e361p-28, 0x1.d2016cbb5e39ap-2, 0x1.c7e8e59999e1fp-1}, /* 154 */
   {0x1.446da1ep-29, 0x1.d4cd039d0ed05p-2, 0x1.c731585f970ebp-1}, /* 155 */
   {0x1.103d328p-29, 0x1.d797767638decp-2, 0x1.c678b3174afe1p-1}, /* 156 */
   {0x1.5814d6p-28, 0x1.da60c7ae9dc22p-2, 0x1.c5bef522be6fbp-1}, /* 157 */
   {-0x1.5e2321ep-29, 0x1.dd28f054cbb3fp-2, 0x1.c5042052c8c42p-1}, /* 158 */
   {-0x1.a259ffep-29, 0x1.dfeff54854631p-2, 0x1.c44833611bc7dp-1}, /* 159 */
   {-0x1.4f28d8p-31, 0x1.e2b5d34665b35p-2, 0x1.c38b2f278ea7ep-1}, /* 160 */
   {-0x1.de571p-36, 0x1.e57a86d137f2p-2, 0x1.c2cd1493d05c2p-1}, /* 161 */
   {0x1.e0d8d14p-29, 0x1.e83e0ffb7bfb4p-2, 0x1.c20de3a08ea07p-1}, /* 162 */
   {-0x1.12a858ep-28, 0x1.eb0067e48baf4p-2, 0x1.c14d9e2bd511ep-1}, /* 163 */
   {0x1.9a17403p-27, 0x1.edc19997a4431p-2, 0x1.c08c413089b2ep-1}, /* 164 */
   {0x1.68c8636p-29, 0x1.f0819163d1bcp-2, 0x1.bfc9d21568f32p-1}, /* 165 */
   {0x1.4cc5eb8p-29, 0x1.f3405a482e11dp-2, 0x1.bf064dd580fc9p-1}, /* 166 */
   {-0x1.fce7cd8p-27, 0x1.f5fde8f3f11d4p-2, 0x1.be41b798f6b97p-1}, /* 167 */
   {-0x1.af8169p-29, 0x1.f8ba4c98a9816p-2, 0x1.bd7c0b1a7f14bp-1}, /* 168 */
   {0x1.6e39e2p-33, 0x1.fb7575d1ea75p-2, 0x1.bcb54cac5dde5p-1}, /* 169 */
   {0x1.30f9256p-28, 0x1.fe2f665dcd168p-2, 0x1.bbed7bd1e17bp-1}, /* 170 */
   {0x1.626de2p-31, 0x1.00740ca0d5fbbp-1, 0x1.bb2499f9fe7a3p-1}, /* 171 */
   {0x1.5cc703p-30, 0x1.01cfc8afeea0ep-1, 0x1.ba5aa650dd495p-1}, /* 172 */
   {-0x1.6191e6p-32, 0x1.032ae54fe4057p-1, 0x1.b98fa2065a5e6p-1}, /* 173 */
   {-0x1.6b1485p-31, 0x1.0485624c328c8p-1, 0x1.b8c38d39737bcp-1}, /* 174 */
   {-0x1.11fbc3ap-29, 0x1.05df3e66a716dp-1, 0x1.b7f668a580fdp-1}, /* 175 */
   {-0x1.0eca7fp-27, 0x1.07387825589ecp-1, 0x1.b728352c44517p-1}, /* 176 */
   {-0x1.8073bc9ep-25, 0x1.089109ef1284dp-1, 0x1.b658f630112edp-1}, /* 177 */
   {-0x1.9dcf0adp-27, 0x1.09e9051603e29p-1, 0x1.b588a13ab750fp-1}, /* 178 */
   {-0x1.06ea9fp-29, 0x1.0b405820e78e7p-1, 0x1.b4b740d3cc07bp-1}, /* 179 */
   {-0x1.36a8d0cp-30, 0x1.0c9704a1ea4e5p-1, 0x1.b3e4d40f5524dp-1}, /* 180 */
   {0x1.63d1f3p-30, 0x1.0ded0bc01a533p-1, 0x1.b3115a3a628afp-1}, /* 181 */
   {0x1.f3181f14p-26, 0x1.0f4270e4787bfp-1, 0x1.b23cd1314c779p-1}, /* 182 */
   {-0x1.f269b78p-29, 0x1.109723e75c5cfp-1, 0x1.b167430cfebdbp-1}, /* 183 */
   {0x1.1d84dc08p-27, 0x1.11eb36bc9db52p-1, 0x1.b090a4915ee88p-1}, /* 184 */
   {-0x1.08e60068p-27, 0x1.133e9ba0061d8p-1, 0x1.afb8fe69a6527p-1}, /* 185 */
   {0x1.cda72abp-27, 0x1.14915d557a7c9p-1, 0x1.aee049bc0aeep-1}, /* 186 */
   {-0x1.f32f95p-30, 0x1.15e36dfb6bb55p-1, 0x1.ae068f6991699p-1}, /* 187 */
   {0x1.138092dp-28, 0x1.1734d6f34d7fp-1, 0x1.ad2bc96c1e1f5p-1}, /* 188 */
   {0x1.6b382dd4p-26, 0x1.188595ae376a5p-1, 0x1.ac4ff962bdb6dp-1}, /* 189 */
   {-0x1.f12fafap-28, 0x1.19d59f592a587p-1, 0x1.ab7326685eb57p-1}, /* 190 */
   {-0x1.2909e5ap-28, 0x1.1b2500aed7ac6p-1, 0x1.aa954823cf815p-1}, /* 191 */
   {-0x1.d66a8978p-25, 0x1.1c73aa0150cf9p-1, 0x1.a9b668fb0503fp-1}, /* 192 */
   {0x1.311ea86p-27, 0x1.1dc1b7db74db1p-1, 0x1.a8d675d9c6cc8p-1}, /* 193 */
   {-0x1.41c02b8p-31, 0x1.1f0f08a1a06a4p-1, 0x1.a7f5853bb4309p-1}, /* 194 */
   {-0x1.ca1f4edp-26, 0x1.205ba57211271p-1, 0x1.a71391146958fp-1}, /* 195 */
   {-0x1.910ce77p-28, 0x1.21a7988f8326bp-1, 0x1.a63092626202fp-1}, /* 196 */
   {0x1.2bfadbeep-25, 0x1.22f2dc71afab6p-1, 0x1.a54c8cd9fd0d9p-1}, /* 197 */
   {-0x1.5f1c02a8p-27, 0x1.243d5df4afb93p-1, 0x1.a4678dbbe5e73p-1}, /* 198 */
   {-0x1.db12b9p-30, 0x1.2587347f493a4p-1, 0x1.a38184db0df23p-1}, /* 199 */
   {-0x1.7b29ep-30, 0x1.26d05490f2f61p-1, 0x1.a29a7a2f40b49p-1}, /* 200 */
   {-0x1.b3ddca4p-29, 0x1.2818be6930629p-1, 0x1.a1b26d8f070d7p-1}, /* 201 */
   {0x1.e112744p-29, 0x1.2960730ff2bcdp-1, 0x1.a0c95e3df5e0ep-1}, /* 202 */
   {-0x1.5269766p-28, 0x1.2aa76dafcbbf4p-1, 0x1.9fdf4fae1df6fp-1}, /* 203 */
   {-0x1.09777e1p-28, 0x1.2bedb1b6b4e15p-1, 0x1.9ef43f6cbe162p-1}, /* 204 */
   {0x1.ae2051fp-28, 0x1.2d333e4617f25p-1, 0x1.9e082e148680ep-1}, /* 205 */
   {-0x1.36f6ced8p-27, 0x1.2e780cb47180ep-1, 0x1.9d1b207f383c3p-1}, /* 206 */
   {-0x1.23fdc6bp-28, 0x1.2fbc23fba2f44p-1, 0x1.9c2d1197130a7p-1}, /* 207 */
   {0x1.bc540ep-33, 0x1.30ff7fd6d967dp-1, 0x1.9b3e0478b961bp-1}, /* 208 */
   {-0x1.cfb4ed7p-28, 0x1.32421da0bf0e9p-1, 0x1.9a4dfb1c89326p-1}, /* 209 */
   {0x1.55802aecp-26, 0x1.3384042a92b1dp-1, 0x1.995cf06920d11p-1}, /* 210 */
   {0x1.60719e4p-28, 0x1.34c52608e3a92p-1, 0x1.986aee6d6837ep-1}, /* 211 */
   {-0x1.cbf2e48p-30, 0x1.36058ac8863b6p-1, 0x1.9777ef832c986p-1}, /* 212 */
   {0x1.9061c32p-27, 0x1.374533ab707dp-1, 0x1.9683f2ad7e2ecp-1}, /* 213 */
   {-0x1.da84dfep-27, 0x1.3884160f9488fp-1, 0x1.958f000fdd50ap-1}, /* 214 */
   {0x1.92e8a74p-29, 0x1.39c23eba6b22ap-1, 0x1.94990dd9cee51p-1}, /* 215 */
   {-0x1.bff5d9ap-29, 0x1.3affa20756bddp-1, 0x1.93a225056084ap-1}, /* 216 */
   {0x1.4c462p-36, 0x1.3c3c4498e98ebp-1, 0x1.92aa41fbb951cp-1}, /* 217 */
   {-0x1.e4613e9p-28, 0x1.3d782261dff62p-1, 0x1.91b167e92d706p-1}, /* 218 */
   {0x1.0eb2964p-30, 0x1.3eb33ed579bbep-1, 0x1.90b794146043cp-1}, /* 219 */
   {-0x1.60abec2p-29, 0x1.3fed94c834d8ap-1, 0x1.8fbcca9583479p-1}, /* 220 */
   {0x1.6954977p-27, 0x1.4127281ddac03p-1, 0x1.8ec1085083553p-1}, /* 221 */
   {0x1.a16fec2p-29, 0x1.425ff1f841235p-1, 0x1.8dc452ca328d3p-1}, /* 222 */
   {-0x1.27bcdd3p-27, 0x1.4397f44aa44f2p-1, 0x1.8cc6a8771e165p-1}, /* 223 */
   {-0x1.60dded4p-28, 0x1.44cf317a563dbp-1, 0x1.8bc8076122736p-1}, /* 224 */
   {-0x1.9a8f405cp-26, 0x1.4605a2b02d705p-1, 0x1.8ac875232f3efp-1}, /* 225 */
   {0x1.32777dcp-27, 0x1.473b532bc5a67p-1, 0x1.89c7e8713120cp-1}, /* 226 */
   {-0x1.1418a7bp-26, 0x1.4870306ca20e2p-1, 0x1.88c670a0ea774p-1}, /* 227 */
   {-0x1.fed182ep-28, 0x1.49a44886b534p-1, 0x1.87c401fdf05e5p-1}, /* 228 */
   {0x1.86144d8p-27, 0x1.4ad796ea1410cp-1, 0x1.86c0a04dbacc5p-1}, /* 229 */
   {0x1.1bc2e6p-33, 0x1.4c0a14640d2afp-1, 0x1.85bc51aa114c2p-1}, /* 230 */
   {-0x1.f53d2fep-28, 0x1.4d3bc5aaa8cd5p-1, 0x1.84b7121b30a13p-1}, /* 231 */
   {-0x1.2e100ap-30, 0x1.4e6cab91556bep-1, 0x1.83b0e0e6b6cccp-1}, /* 232 */
   {-0x1.fa58c62p-29, 0x1.4f9cc1c69fddep-1, 0x1.82a9c1c1ab463p-1}, /* 233 */
   {0x1.bb491ep-33, 0x1.50cc09fdcbd92p-1, 0x1.81a1b3342f858p-1}, /* 234 */
   {0x1.a11541p-28, 0x1.51fa82c3aa029p-1, 0x1.8098b67ea8509p-1}, /* 235 */
   {0x1.ab0a5d3p-27, 0x1.53282b20b96b6p-1, 0x1.7f8ecc791953p-1}, /* 236 */
   {-0x1.cba0438p-28, 0x1.5454fe43a7d7cp-1, 0x1.7e83f96af78ap-1}, /* 237 */
   {-0x1.0dd83a4p-29, 0x1.5581033a81573p-1, 0x1.7d783712e20ecp-1}, /* 238 */
   {-0x1.e9a8299p-28, 0x1.56ac33fbb8253p-1, 0x1.7c6b8acf90fa6p-1}, /* 239 */
   {0x1.225c4aap-29, 0x1.57d6939d4b513p-1, 0x1.7b5df1da18065p-1}, /* 240 */
   {-0x1.82e66ep-27, 0x1.59001b9e64d79p-1, 0x1.7a4f72157cfdfp-1}, /* 241 */
   {0x1.51a6a354p-26, 0x1.5a28d5b36d597p-1, 0x1.794002a7c9023p-1}, /* 242 */
   {0x1.13917f4p-26, 0x1.5b50b4e10bec1p-1, 0x1.782faf6dc7ba2p-1}, /* 243 */
   {0x1.49310ccp-30, 0x1.5c77bc15ab4efp-1, 0x1.771e75c43942ep-1}, /* 244 */
   {0x1.24d493cp-30, 0x1.5d9dee9de49dbp-1, 0x1.760c529bc17bp-1}, /* 245 */
   {-0x1.04638f7p-26, 0x1.5ec347044e0f4p-1, 0x1.74f94b0af972p-1}, /* 246 */
   {-0x1.3f41b28p-29, 0x1.5fe7cb834600cp-1, 0x1.73e55936a516p-1}, /* 247 */
   {-0x1.a5f6f5cp-30, 0x1.610b7515d1562p-1, 0x1.72d083b8214ebp-1}, /* 248 */
   {0x1.19fb2ep-28, 0x1.622e459eafbc1p-1, 0x1.71bac8c7b0592p-1}, /* 249 */
   {-0x1.56d2c2bp-28, 0x1.6350396fe4e62p-1, 0x1.70a42bec51665p-1}, /* 250 */
   {-0x1.3c156c2p-28, 0x1.64715385bed93p-1, 0x1.6f8caa4969708p-1}, /* 251 */
   {-0x1.f23e576p-29, 0x1.659191d2fd57fp-1, 0x1.6e7445d74f711p-1}, /* 252 */
   {0x1.1e4be38p-30, 0x1.66b0f41d484c4p-1, 0x1.6d5afecd4938dp-1}, /* 253 */
   {-0x1.397cc8d8p-27, 0x1.67cf76eac73dfp-1, 0x1.6c40d89625f63p-1}, /* 254 */
   {-0x1.202f686p-28, 0x1.68ed1e0990551p-1, 0x1.6b25cf728c35p-1}, /* 255 */
};

// Multiply exactly a and b, such that *hi + *lo = a * b.
static void a_mul(double *hi, double *lo, double a, double b) {
  *hi = a * b;
  *lo = CRM_FMA(a, b, -*hi);
}

/* Multiply a double with a double double : a * (bh + bl)
   with error bounded by ulp(lo) */
static void s_mul(double *hi, double *lo, double a, double bh, double bl) {
  a_mul(hi, lo, a, bh); /* exact */
  *lo = CRM_FMA(a, bl, *lo);
}

// Returns (ah + al) * (bh + bl) - (al * bl)
static void d_mul(double *hi, double *lo, double ah, double al, double bh, double bl) {
  double s, t;

  a_mul(hi, &s, ah, bh);
  t = CRM_FMA(al, bh, s);
  *lo = CRM_FMA(ah, bl, t);
}

static void fast_two_sum(double *hi, double *lo, double a, double b) {
  double e;

  *hi = a + b;
  e = *hi - a; /* exact */
  *lo = b - e; /* exact */
}

/* Put in h+l an approximation of sin2pi(xh+xl),
   for 2^-24 <= xh+xl < 2^-11 + 2^-24,
   and |xl| < 2^-52.36, with absolute error < 2^-77.09.
   Assume uh + ul approximates (xh+xl)^2. */
static void evalPSfast(double *h, double *l, double xh, double xl, double uh, double ul) {
  double t;
  *h = sc_PSfast[4];                      // degree 7
  *h = CRM_FMA(*h, uh, sc_PSfast[3]);     // degree 5
  *h = CRM_FMA(*h, uh, sc_PSfast[2]);     // degree 3
  s_mul(h, l, *h, uh, ul);
  fast_two_sum(h, &t, sc_PSfast[0], *h);
  *l += sc_PSfast[1] + t;
  // multiply by xh+xl
  d_mul(h, l, *h, *l, xh, xl);
}

/* Put in h+l an approximation of cos2pi(xh+xl),
   for 2^-24 <= xh+xl < 2^-11 + 2^-24,
   and |xl| < 2^-52.36, with relative error < 2^-69.96.
   Assume uh + ul approximates (xh+xl)^2. */
static void evalPCfast(double *h, double *l, double uh, double ul) {
  double t;
  *h = sc_PCfast[4];                      // degree 6
  *h = CRM_FMA(*h, uh, sc_PCfast[3]);     // degree 4
  *h = CRM_FMA(*h, uh, sc_PCfast[2]);     // degree 2
  s_mul(h, l, *h, uh, ul);
  fast_two_sum(h, &t, sc_PCfast[0], *h);
  *l += sc_PCfast[1] + t;
}

/* Put in Y an approximation of sin2pi(X), for 0 <= X < 2^-11,
   where X2 approximates X^2. */
static void evalPS(dint64_t *Y, dint64_t *X, dint64_t *X2) {
  mul_dint_21(Y, X2, sc_PS + 5); // degree 11
  add_dint(Y, Y, sc_PS + 4);     // degree 9
  mul_dint(Y, Y, X2);
  add_dint(Y, Y, sc_PS + 3);     // degree 7
  mul_dint(Y, Y, X2);
  add_dint(Y, Y, sc_PS + 2);     // degree 5
  mul_dint(Y, Y, X2);
  add_dint(Y, Y, sc_PS + 1);     // degree 3
  mul_dint(Y, Y, X2);
  add_dint(Y, Y, sc_PS + 0);     // degree 1
  mul_dint(Y, Y, X);             // multiply by X
}

/* Put in Y an approximation of cos2pi(X), for 0 <= X < 2^-11,
   where X2 approximates X^2. */
static void evalPC(dint64_t *Y, dint64_t *X2) {
  mul_dint_21(Y, X2, sc_PC + 5); // degree 10
  add_dint(Y, Y, sc_PC + 4);     // degree 8
  mul_dint(Y, Y, X2);
  add_dint(Y, Y, sc_PC + 3);     // degree 6
  mul_dint(Y, Y, X2);
  add_dint(Y, Y, sc_PC + 2);     // degree 4
  mul_dint(Y, Y, X2);
  add_dint(Y, Y, sc_PC + 1);     // degree 2
  mul_dint(Y, Y, X2);
  add_dint(Y, Y, sc_PC + 0);     // degree 0
}

// normalize X such that X->hi has its most significant bit set (if X <> 0)
static void sc_normalize(dint64_t *X) {
  int cnt;
  if (X->hi != 0) {
    cnt = __builtin_clzll(X->hi);
    if (cnt) {
      X->hi = (X->hi << cnt) | (X->lo >> (64 - cnt));
      X->lo = X->lo << cnt;
    }
    X->ex -= cnt;
  } else if (X->lo != 0) {
    cnt = __builtin_clzll(X->lo);
    X->hi = X->lo << cnt;
    X->lo = 0;
    X->ex -= 64 + cnt;
  }
}

/* Approximate X/(2pi) mod 1. If Xin is the input value, and Xout the
   output value, we have:
   |Xout - (Xin/(2pi) mod 1)| < 2^-126.67*|Xout|
   Assert X is normalized at input, and normalize X at output. */
static void sc_reduce(dint64_t *X) {
  int e = (int)X->ex;
  crm_u128 u;
  int i, f;
  uint64_t c[5];
  uint64_t tiny;

  if (e <= 1) // |X| < 2
  {
    /* multiply by T[0]/2^64 + T[1]/2^128, where
       |T[0]/2^64 + T[1]/2^128 - 1/(2pi)| < 2^-130.22 */
    u = u128_mul(X->hi, sc_T[1]);
    tiny = u.lo;
    X->lo = u.hi;
    u = u128_mul(X->hi, sc_T[0]);
    X->lo += u.lo;
    X->hi = u.hi + (X->lo < u.lo);
    e = (int)X->ex;
    sc_normalize(X);
    e = e - (int)X->ex;
    // put the upper e bits of tiny into X->lo
    if (e) X->lo |= tiny >> (64 - e);
    return;
  }

  // now 2 <= e <= 1024

  /* Up to 4 consecutive values of T[i] can contribute (only 3 when e is a
     multiple of 64). */
  i = (e < 127) ? 0 : (e - 127 + 64 - 1) / 64; // ceil((e-127)/64)
  // 0 <= i <= 15
  u = u128_mul(X->hi, sc_T[i + 3]); // i+3 <= 18
  c[0] = u.lo;
  c[1] = u.hi;
  u = u128_mul(X->hi, sc_T[i + 2]);
  c[1] += u.lo;
  c[2] = u.hi + (c[1] < u.lo);
  u = u128_mul(X->hi, sc_T[i + 1]);
  c[2] += u.lo;
  c[3] = u.hi + (c[2] < u.lo);
  u = u128_mul(X->hi, sc_T[i]);
  c[3] += u.lo;
  c[4] = u.hi + (c[3] < u.lo);

  f = e - 64 * i; // hi*T[i]/2^128 is multiplied by 2^f
  /* now shift c[0..4] by f bits to the left */
  if (f < 64) {
    X->hi = (c[4] << f) | (c[3] >> (64 - f));
    X->lo = (c[3] << f) | (c[2] >> (64 - f));
    tiny = (c[2] << f) | (c[1] >> (64 - f));
  } else if (f == 64) {
    X->hi = c[3];
    X->lo = c[2];
    tiny = c[1];
  } else /* 65 <= f <= 127: this case can only occur when e >= 65 */
  {
    int g = f - 64; /* 1 <= g <= 63 */
    uint64_t uu;
    /* we compute an extra term */
    uu = u128_mul(X->hi, sc_T[i + 4]).hi; // i+4 <= 19
    c[0] += uu;
    c[1] += (c[0] < uu);
    c[2] += (c[0] < uu) && c[1] == 0;
    c[3] += (c[0] < uu) && c[1] == 0 && c[2] == 0;
    c[4] += (c[0] < uu) && c[1] == 0 && c[2] == 0 && c[3] == 0;
    X->hi = (c[3] << g) | (c[2] >> (64 - g));
    X->lo = (c[2] << g) | (c[1] >> (64 - g));
    tiny = (c[1] << g) | (c[0] >> (64 - g));
  }
  X->ex = 0;
  sc_normalize(X);
  if (X->ex < 0) // put the upper -ex bits of tiny into low bits of lo
    X->lo |= tiny >> (64 + X->ex);
}

/* Given Xin:=X with 0 <= Xin < 1, return i and modify X such that
   Xin = i/2^11 + Xout, with 0 <= Xout < 2^-11.
   This operation is exact. */
static int sc_reduce2(dint64_t *X) {
  int sh, i;
  if (X->ex <= -11) return 0;
  sh = (int)(64 - 11 - X->ex);
  i = (int)(X->hi >> sh);
  X->hi = X->hi & ((1ull << sh) - 1);
  sc_normalize(X);
  return i;
}

/* h+l <- c1/2^64 + c0/2^128 */
static void set_dd(double *h, double *l, uint64_t c1, uint64_t c0) {
  uint64_t e, f, g;
  b64u64_u t;
  if (c1) {
    e = (uint64_t)__builtin_clzll(c1);
    if (e) {
      c1 = (c1 << e) | (c0 >> (64 - e));
      c0 = c0 << e;
    }
    f = 0x3fe - e;
    t.u = (f << 52) | ((c1 << 1) >> 12);
    *h = t.f;
    c0 = (c1 << 53) | (c0 >> 11);
    if (c0) {
      g = (uint64_t)__builtin_clzll(c0);
      if (g) c0 = c0 << g;
      t.u = ((f - 53 - g) << 52) | ((c0 << 1) >> 12);
      *l = t.f;
    } else
      *l = 0;
  } else if (c0) {
    e = (uint64_t)__builtin_clzll(c0);
    f = 0x3fe - 64 - e;
    c0 = c0 << (e + 1); // most significant bit shifted out
    /* put the upper 52 bits of c0 into h */
    t.u = (f << 52) | (c0 >> 12);
    *h = t.f;
    /* put the lower 12 bits of c0 into l */
    c0 = c0 << 52;
    if (c0) {
      g = (uint64_t)__builtin_clzll(c0);
      c0 = c0 << (g + 1);
      t.u = ((f - 64 - g) << 52) | (c0 >> 12);
      *l = t.f;
    } else
      *l = 0;
  } else
    *h = *l = 0;
}

/* Assuming 0x1.7137449123ef6p-26 < x < +Inf,
   return i and set h,l such that i/2^11+h+l approximates frac(x/(2pi)).
   Put in err1 a bound for the absolute error:
   | i/2^11 + h + l - frac(x/(2pi)) |. */
static int reduce_fast(double *h, double *l, double x, double *err1) {
  double i;
  if (__builtin_expect(x <= 0x1.921fb54442d17p+2, 1)) // x < 2*pi
  {
    /* | CH+CL - 1/(2pi) | < 2^-110.523 */
    const double CH = 0x1.45f306dc9c883p-3, CL = -0x1.6b01ec5417056p-57;
    a_mul(h, l, CH, x); // exact
    *l = CRM_FMA(CL, x, *l);
    *err1 = 0x1.d9p-105 * *h; // error < 2^-104.116 * h
  } else // x > 0x1.921fb54442d17p+2
  {
    b64u64_u t;
    int e;
    uint64_t m;
    uint64_t c[3];
    crm_u128 u;
    t.f = x;
    e = (int)((t.u >> 52) & 0x7ff); /* 1025 <= e <= 2046 */
    m = (1ull << 52) | (t.u & 0xfffffffffffffull);
    // x = m/2^53 * 2^(e-1022)
    if (e <= 1074) // 1025 <= e <= 1074: 2^2 <= x < 2^52
    {
      u = u128_mul(m, sc_T[1]);
      c[0] = u.lo;
      c[1] = u.hi;
      u = u128_mul(m, sc_T[0]);
      c[1] += u.lo;
      c[2] = u.hi + (c[1] < u.lo);
      e = 1075 - e; // 1 <= e <= 50
      // e is the number of low bits of C[2] contributing to frac(x/(2pi))
    } else // 1075 <= e <= 2046, 2^52 <= x < 2^1024
    {
      int ii = (e - 1138 + 63) / 64; // i = ceil((e-1138)/64), 0 <= i <= 15
      u = u128_mul(m, sc_T[ii + 2]);
      c[0] = u.lo;
      c[1] = u.hi;
      u = u128_mul(m, sc_T[ii + 1]);
      c[1] += u.lo;
      c[2] = u.hi + (c[1] < u.lo);
      u = u128_mul(m, sc_T[ii]);
      c[2] += u.lo;
      e = 1139 + (ii << 6) - e; // 1 <= e <= 64
      // e is the number of low bits of C[2] contributing to frac(x/(2pi))
    }
    if (e == 64) {
      c[0] = c[1];
      c[1] = c[2];
    } else {
      c[0] = (c[1] << (64 - e)) | c[0] >> e;
      c[1] = (c[2] << (64 - e)) | c[1] >> e;
    }
    set_dd(h, l, c[1], c[0]);
    /* set_dd() ensures |h| < 1 and |l| < ulp(h) <= 2^-53 */
    *err1 = 0x1.01p-76;
  }

  i = floor(*h * 0x1p11);
  *h = CRM_FMA(i, -0x1p-11, *h);
  return (int)i;
}

/* Put in h+l an approximation of sin(x), and in hc+lc an approximation of cos(x),
   and return the maximal absolute error (for both). */
static double sincos_fast(double *h, double *l, double *hc, double *lc, double x) {
  int neg = x < 0; // should we negate the sin value
  int negc;        // should we negate the cos value
  int is_sin = 1;  // does the reduce argument approximate sin or cos
  double absx = neg ? -x : x;
  double err1;
  int i;
  double sh, sl, ch, cl, uh, ul;
  double Sh, Sl, Ch, Cl;
  static const double sgn[2] = {1.0, -1.0};
  static const double err = 0x1.81p-69; // maximal error of both cases (see sin.c)

  /* now x > 0x1.7137449123ef6p-26 */
  i = reduce_fast(h, l, absx, &err1);

  // if i >= 2^10: 1/2 <= frac(x/(2pi)) < 1 thus pi <= x <= 2pi
  // we use sin(pi+x) = -sin(x), cos(pi+x) = -cos(x)
  neg = neg ^ (i >> 10);
  negc = i >> 10;
  i = i & 0x3ff;

  // now i < 2^10
  // if i >= 2^9: 1/4 <= frac(x/(2pi)) < 1/2 thus pi/2 <= x <= pi
  // we use sin(pi/2+x) = cos(x), cos(pi/2+x) = -sin(x)
  is_sin = is_sin ^ (i >> 9);
  negc = negc ^ (i >> 9);
  i = i & 0x1ff;

  // now 0 <= i < 2^9
  // if i >= 2^8: 1/8 <= frac(x/(2pi)) < 1/4
  // we use sin(pi/2-x) = cos(x), cos(pi/2-x) = sin(x)
  if (i & 0x100) // case pi/4 <= x_red <= pi/2
  {
    is_sin = !is_sin;
    i = 0x1ff - i;
    *h = 0x1p-11 - *h;
    *l = -*l;
  }

  /* since the SC[] table evaluates at i/2^11 + SC[i][0] and not at i/2^11,
     we must subtract SC[i][0] from h+l */
  *h -= sc_SC[i][0];
  a_mul(&uh, &ul, *h, *h);
  ul = CRM_FMA(*h + *h, *l, ul);
  // uh+ul approximates (h+l)^2
  evalPSfast(&sh, &sl, *h, *l, uh, ul);
  evalPCfast(&ch, &cl, uh, ul);
  if (is_sin) {
    /* sin(x) ~ SC[i][2] * (sh + sl) + SC[i][1] * (ch + cl) */
    /* cos(x) ~ SC[i][2] * (ch + cl) - SC[i][1] * (sh + sl) */
    s_mul(&Sh, &Sl, sgn[neg] * sc_SC[i][2], sh, sl);
    s_mul(&Ch, &Cl, sgn[neg] * sc_SC[i][1], ch, cl);
    fast_two_sum(h, l, Ch, Sh);
    *l += Sl + Cl;
    s_mul(&Ch, &Cl, sgn[negc] * sc_SC[i][2], ch, cl);
    s_mul(&Sh, &Sl, sgn[negc] * sc_SC[i][1], sh, sl);
    fast_two_sum(hc, lc, Ch, -Sh);
    *lc += Cl - Sl;
  } else {
    /* sin(x) ~ SC[i][2] * (ch + cl) - SC[i][1] * (sh + sl) */
    /* cos(x) ~ -SC[i][2] * (sh + sl) - SC[i][1] * (ch + cl) */
    s_mul(&Ch, &Cl, sgn[neg] * sc_SC[i][2], ch, cl);
    s_mul(&Sh, &Sl, sgn[neg] * sc_SC[i][1], sh, sl);
    fast_two_sum(h, l, Ch, -Sh);
    *l += Cl - Sl;
    s_mul(&Sh, &Sl, sgn[negc] * sc_SC[i][2], sh, sl);
    s_mul(&Ch, &Cl, sgn[negc] * sc_SC[i][1], ch, cl);
    fast_two_sum(hc, lc, Ch, Sh);
    *lc += Sl + Cl;
  }
  return err + err1;
}

/* The common part of sin_accurate and cos_accurate: U approximates sin|x| (want_cos = 0) or cos|x| (want_cos = 1)
   with a relative error below 2^-122.650; returns whether the result is to be negated. */
static int sincos_accurate_u(dint64_t *U, double absx, int want_cos) {
  dint64_t X[1], V[1], X2[1];
  int neg = 0, is_sin = !want_cos, i;
  dint_fromd(X, absx);

  /* reduce argument */
  sc_reduce(X);

  // now |X - x/(2pi) mod 1| < 2^-126.67*X, with 0 <= X < 1.

  // Write X = i/2^11 + r with 0 <= r < 2^11.
  i = sc_reduce2(X); // exact

  if (i & 0x400) // pi <= x < 2*pi: sin(x) = -sin(x-pi), cos(x) = -cos(x-pi)
  {
    neg = 1;
    i = i & 0x3ff;
  }

  // now i < 2^10

  if (i & 0x200) // pi/2 <= x < pi: sin(x) = cos(x-pi/2), cos(x) = -sin(x-pi/2)
  {
    if (want_cos) neg = !neg;
    is_sin = !is_sin;
    i = i & 0x1ff;
  }

  // now 0 <= i < 2^9

  if (i & 0x100)
  // pi/4 <= x < pi/2: sin(x) = cos(pi/2-x), cos(x) = sin(pi/2-x)
  {
    is_sin = !is_sin;
    X->sgn = 1;                     // negate X
    add_dint(X, &sc_MAGIC, X);      // X -> 2^-11 - X
    // here: 256 <= i <= 511
    i = 0x1ff - i;
    // now 0 <= i < 256
  }

  // now 0 <= i < 256 and 0 <= X < 2^-11

  mul_dint(X2, X, X); // X2 approximates X^2
  evalPC(U, X2);      // cos2pi(X)
  evalPS(V, X, X2);   // sin2pi(X)
  if (is_sin) {
    // sin2pi(R) ~ sin2pi(i/2^11)*cos2pi(X)+cos2pi(i/2^11)*sin2pi(X)
    mul_dint(U, sc_S + i, U);
    mul_dint(V, sc_C + i, V);
  } else {
    // cos2pi(R) ~ cos2pi(i/2^11)*cos2pi(X)-sin2pi(i/2^11)*sin2pi(X)
    mul_dint(U, sc_C + i, U);
    mul_dint(V, sc_S + i, V);
    V->sgn = 1 - V->sgn; // negate V
  }
  add_dint(U, U, V);
  return neg;
}

/* The total error is bounded by |U| * 2^-122.650: at most 41 ulps relatively to U->lo. Returns whether the upper 54
   bits are not determined (a hard-to-round case). */
static int sincos_hard(const dint64_t *U) {
  uint64_t err = 41;
  uint64_t hi0, hi1, lo0, lo1;
  lo0 = U->lo - err;
  hi0 = U->hi - (lo0 > U->lo);
  lo1 = U->lo + err;
  hi1 = U->hi + (lo1 < U->lo);
  /* check the upper 54 bits are equal */
  return (hi0 >> 10) != (hi1 >> 10);
}

/* Assume x is a regular number, and |x| > 0x1.7137449123ef6p-26. */
static double sin_accurate(double x) {
  double absx = (x > 0) ? x : -x;
  dint64_t U[1];
  int neg = sincos_accurate_u(U, absx, 0) ^ (x < 0);
  if (sincos_hard(U)) {
    static const double exceptions[][3] = {
        {0x1.e0000000001c2p-20, 0x1.dfffffffff02ep-20, 0x1.dcba692492527p-146},
        /* the following worst case was reported by Erik E., it has 68
           identical bits after the round bit */
        {0x1.6ac5b262ca1ffp+849, 0x1p+0, -0x1.2b089ea1e692bp-123},
    };
    int j;
    for (j = 0; j < 2; j++) {
      if (absx == exceptions[j][0])
        return (x > 0) ? exceptions[j][1] + exceptions[j][2] : -exceptions[j][1] - exceptions[j][2];
    }
    /* if we go here, we have a hard-to-round case, but since all hard-to-round
       cases are known and pass all tests, we are ok */
  }
  if (neg) U->sgn = 1 - U->sgn;
  return dint_tod(U);
}

/* Assume x is a regular number and x > 0x1.6a09e667f3bccp-27. */
static double cos_accurate(double x) {
  dint64_t U[1];
  int neg = sincos_accurate_u(U, x, 1);
  if (sincos_hard(U)) {
    static const double exceptions[][3] = {
        {0x1.8000000000009p-23, 0x1.fffffffffff7p-1, 0x1.b56666666666cp-143},
        {0x1.8000000000024p-22, 0x1.ffffffffffdcp-1, 0x1.b56666666667ep-137},
        {0x1.800000000009p-21, 0x1.ffffffffff7p-1, 0x1.b5666666666c4p-131},
        {0x1.20000000000f3p-20, 0x1.fffffffffebcp-1, 0x1.37642666666fdp-127},
        {0x1.800000000024p-20, 0x1.fffffffffdcp-1, 0x1.b5666666667ddp-125},
    };
    int k;
    for (k = 0; k < 5; k++) {
      if (x == exceptions[k][0]) return exceptions[k][1] + exceptions[k][2];
    }
  }
  if (neg) U->sgn = 1 - U->sgn;
  return dint_tod(U);
}

/* sin(x) in *s when want & 1, cos(x) in *c when want & 2 */
static void crm_sincos_want(double x, double *s, double *c, int want) {
  b64u64_u t;
  int e;
  uint64_t ux;
  double h, l, hc, lc, err, right, right_c;
  t.f = x;
  e = (int)((t.u >> 52) & 0x7ff);

  if (__builtin_expect(e == 0x7ff, 0)) /* NaN, +Inf and -Inf. */
  {
    t.u = ~0ull;
    *s = t.f;
    *c = t.f;
    return;
  }

  /* now x is a regular number */

  /* For |x| <= 0x1.6a09e667f3bccp-27, sin(x) round to x and cos(x) rounds to 1
     (to nearest) */
  ux = t.u & 0x7fffffffffffffffull;
  if (ux <= 0x3e46a09e667f3bccull) // |x| <= 0x1.6a09e667f3bccp-27
  {
    // Taylor expansion of sin(x) is x - x^3/6 around zero
    // for x=-0, fma (x, -0x1p-54, x) returns +0
    *s = (x == 0) ? x : CRM_FMA(x, -0x1p-54, x);
    *c = (x == 0) ? 1.0 : 1.0 - 0x1p-54;
    return;
  }

  // now |x| > 0x1.6a09e667f3bccp-27
  err = sincos_fast(&h, &l, &hc, &lc, x);
  *s = h + (l - err);
  right = h + (l + err);
  *c = hc + (lc - err);
  right_c = hc + (lc + err);
  if ((want & 1) && *s != right) *s = sin_accurate(x);
  // cos_accurate expects x > 0
  if ((want & 2) && *c != right_c) *c = cos_accurate((x > 0) ? x : -x);
}

void mrbbc_crm_sincos(double x, double *s, double *c) { crm_sincos_want(x, s, c, 3); }

double mrbbc_crm_sin(double x) {
  double s, c;
  crm_sincos_want(x, &s, &c, 1);
  return s;
}

double mrbbc_crm_cos(double x) {
  double s, c;
  crm_sincos_want(x, &s, &c, 2);
  return c;
}

/* ---- atan2: CORE-MATH src/binary64/atan2/atan2.c and tint.h ---- */

/* a triple-word: (h/2^64 + m/2^128 + l/2^192) * 2^ex * (-1)^sgn */
typedef struct { uint64_t h, m, l; int64_t ex; uint64_t sgn; } tint_t;

static const tint_t at_ZERO = {.h = 0, .m = 0, .l = 0, .ex = -1076, .sgn = 0};
static const tint_t at_ONE = {.h = 0x8000000000000000ull, .m = 0, .l = 0, .ex = 1, .sgn = 0};
static const tint_t at_PI = {.h = 0xc90fdaa22168c234ull, .m = 0xc4c6628b80dc1cd1ull, .l = 0x29024e088a67cc74ull, .ex = 2,
                             .sgn = 0};
static const tint_t at_PI2 = {.h = 0xc90fdaa22168c234ull, .m = 0xc4c6628b80dc1cd1ull, .l = 0x29024e088a67cc74ull,
                              .ex = 1, .sgn = 0};

/* the upper 128 bits (h, m) */
static crm_u128 tint_H(const tint_t *a) { return u128_make(a->h, a->m); }

static void tint_set_H(tint_t *a, crm_u128 H) {
  a->h = H.hi;
  a->m = H.lo;
}

static void mul_tint(tint_t *r, const tint_t *a, const tint_t *b) {
  tint_t res;
  crm_u128 rh = u128_mul(a->h, b->h), rm1 = u128_mul(a->h, b->m), rm2 = u128_mul(a->m, b->h);
  crm_u128 rl1 = u128_mul(a->h, b->l), rl2 = u128_mul(a->m, b->m), rl3 = u128_mul(a->l, b->h);
  crm_u128 s;
  uint64_t h, l, cm;
  res.ex = a->ex + b->ex;
  res.sgn = a->sgn ^ b->sgn;
  res.h = rh.hi;
  res.m = rh.lo;
  res.l = rm1.lo;
  h = rm1.hi;
  res.m += h;
  res.h += res.m < h; // no overflow possible
  l = rm2.lo;
  h = rm2.hi;
  res.l += l;
  cm = res.l < l; // carry at res.m
  res.m += h;
  res.h += res.m < h; // no overflow possible
  s = u128_add(u128_add(u128_make(0, rl1.hi), u128_make(0, rl2.hi)), u128_make(0, rl3.hi));
  l = s.lo;
  cm += s.hi;
  res.l += l;
  cm += res.l < l; // carry at res.m
  res.m += cm;
  res.h += res.m < cm;
  /* Note: if one of the operands was zero, then h = m = l = 0,
     and the normalization keeps r=0. */
  if (!(res.h >> 63)) // normalize
  {
    res.h = (res.h << 1) | (res.m >> 63);
    res.m = (res.m << 1) | (res.l >> 63);
    res.l = res.l << 1;
    res.ex--;
  }
  *r = res;
}

static int tint_zero_p(const tint_t *a) { return a->h == 0; }

static int crm_cmpu64(uint64_t a, uint64_t b) { return (a > b) - (a < b); }

static int cmp_tint_abs(const tint_t *a, const tint_t *b) {
  int c;
  if (tint_zero_p(a)) return tint_zero_p(b) ? 0 : -1;
  if (tint_zero_p(b)) return +1;
  c = crm_cmp(a->ex, b->ex);
  if (c) return c;
  c = u128_cmp(tint_H(a), tint_H(b));
  if (c) return c;
  return crm_cmpu64(a->l, b->l);
}

/* the 192-bit significand of b shifted right (rshift) or left (lshift) by k bits, in a (whose ex and sgn are kept) */
static void tint_rshift(tint_t *a, const tint_t *b, uint64_t k) {
  crm_u128 H = tint_H(b);
  if (k == 0) {
    tint_set_H(a, H);
    a->l = b->l;
  } else if (k < 64) {
    tint_set_H(a, u128_shr(H, (unsigned)k));
    a->l = (H.lo << (64 - k)) | (b->l >> k);
  } else if (k == 64) {
    tint_set_H(a, u128_shr(H, 64));
    a->l = H.lo;
  } else if (k < 128) {
    tint_set_H(a, u128_shr(H, (unsigned)k));
    a->l = u128_shr(H, (unsigned)(k - 64)).lo;
  } else if (k < 192) {
    tint_set_H(a, u128_make(0, 0));
    a->l = u128_shr(H, (unsigned)(k - 64)).lo;
  } else {
    tint_set_H(a, u128_make(0, 0));
    a->l = 0;
  }
}

static void tint_lshift(tint_t *a, const tint_t *b, uint64_t k) {
  crm_u128 H = tint_H(b), L = u128_make(0, b->l);
  if (k == 0) {
    tint_set_H(a, H);
    a->l = b->l;
  } else if (k < 64) {
    crm_u128 r = u128_shl(H, (unsigned)k);
    r.lo |= b->l >> (64 - k);
    tint_set_H(a, r);
    a->l = b->l << k;
  } else if (k == 64) {
    tint_set_H(a, u128_make(H.lo, b->l));
    a->l = 0;
  } else if (k < 128) {
    crm_u128 r = u128_shl(H, (unsigned)k), s = u128_shl(L, (unsigned)(k - 64));
    r.hi |= s.hi;
    r.lo |= s.lo;
    tint_set_H(a, r);
    a->l = 0;
  } else if (k < 192) {
    tint_set_H(a, u128_shl(L, (unsigned)(k - 64)));
    a->l = 0;
  } else {
    tint_set_H(a, u128_make(0, 0));
    a->l = 0;
  }
}

/* the number of leading zero bits of the 192-bit significand of t (not zero) */
static uint64_t tint_clz(const tint_t *t) {
  return t->h ? (uint64_t)__builtin_clzll(t->h)
              : (t->m ? 64 + (uint64_t)__builtin_clzll(t->m) : 128 + (uint64_t)__builtin_clzll(t->l));
}

/* the significand of a minus that of t, in t (no borrow out) */
static void tint_sub_sig(tint_t *t, const tint_t *a) {
  crm_u128 H;
  uint64_t l = a->l - t->l;
  H = u128_sub(tint_H(a), tint_H(t));
  H = u128_sub(H, u128_make(0, l > a->l));
  t->l = l;
  tint_set_H(t, H);
}

static void add_tint(tint_t *r, const tint_t *a_in, const tint_t *b_in) {
  tint_t a = *a_in, b = *b_in, res, t[1];
  uint64_t sh;
  switch (cmp_tint_abs(&a, &b)) {
  case 0: // |a| = |b|, return 0 or 2*a (exact)
    if (a.sgn ^ b.sgn) {
      *r = at_ZERO;
      return;
    }
    res = a;
    res.ex++;
    *r = res;
    return;
  case -1: // |a| < |b|
    {
      tint_t tmp = a;
      a = b;
      b = tmp;
      break; // fall through the case |a| > |b|
    }
  }

  sh = (uint64_t)(a.ex - b.ex);
  tint_rshift(t, &b, sh);

  if (a.sgn ^ b.sgn) { // opposite signs, it's a subtraction
    uint64_t ex;
    tint_sub_sig(t, &a);
    ex = tint_clz(t);
    if (ex <= 1 || sh == 0) {
      tint_lshift(&res, t, ex);
      res.ex = a.ex - (int64_t)ex;
    } else { // ex >= 2 and sh >= 1
      uint64_t ex1;
      tint_lshift(t, &b, ex - sh);
      tint_lshift(&res, &a, ex);
      tint_sub_sig(t, &res);
      ex1 = tint_clz(t);
      tint_lshift(&res, t, ex1);
      res.ex = a.ex - (int64_t)(ex + ex1);
    }
  } else { // same signs, it's an addition
    crm_u128 ah = tint_H(&a), H;
    uint64_t al = a.l, cl, ch;
    res.l = al + t->l;
    cl = res.l < al;
    H = u128_add(ah, tint_H(t));
    ch = u128_cmp(H, ah) < 0;
    H = u128_add(H, u128_make(0, cl));
    ch += u128_cmp(H, u128_make(0, cl)) < 0;
    if (ch) { // can be at most 1
      res.ex = a.ex + 1;
      res.l = (H.lo << 63) | (res.l >> 1);
      H = u128_shr(H, 1);
      H.hi |= ch << 63;
    } else
      res.ex = a.ex;
    tint_set_H(&res, H);
  }
  res.sgn = a.sgn;
  *r = res;
}

static void tint_fromd(tint_t *a, double x) {
  b64u64_u u;
  uint64_t ax;
  int64_t e;
  u.f = x;
  a->sgn = u.u >> 63;
  ax = u.u & 0x7fffffffffffffffull;
  e = (int64_t)(ax >> 52);
  if (__builtin_expect(e != 0, 1)) { // normal
    a->ex = e - 0x3fe;
    a->h = (1ull << 63) | (ax << 11);
  } else { // subnormal
    e = __builtin_clzll(ax);
    a->ex = -0x3f2 - e;
    a->h = ax << e;
  }
  a->m = a->l = 0;
}

static double as_ldexp(double x, int64_t i) {
  b64u64_u ix;
  ix.f = x;
  ix.u += (uint64_t)i << 52;
  return ix.f;
}

static double tint_tod(const tint_t *a, uint64_t err) {
  uint64_t hh = a->h, mm = a->m, ll = a->l, low;
  int ex = (int)a->ex;
  double h, l, s;
  static const double S[2] = {1.0, -1.0};
  if (a->ex >= 1025) // overflow: |a| >= 2^1024
    return a->sgn ? -0x1p1023 - 0x1p1023 : 0x1p1023 + 0x1p1023;
  if (a->ex <= -1074) // underflow: |a| < 2^-1074
  {
    int mid;
    if (a->ex < -1074) // |a| < 2^-1075
      return (a->sgn ? -0x1p-1074 : 0x1p-1074) * 0.5;
    mid = a->h == (1ull << 63) && a->m == 0 && a->l == 0;
    return (a->sgn ? -0x1p-1074 : 0x1p-1074) * (mid ? 0.5 : 0.75);
  }
  low = hh & 0x7ff; // low 11 bits from a->h
  /* CORE-MATH reports a hard case it cannot round here (and exits); none is known. */
  if (ex <= -1022) // subnormal case
  {
    int sh = -1021 - ex; // 1 <= sh <= 52
    ll = (mm << (64 - sh)) | (ll >> sh) | (ll > 0);
    mm = (hh << (64 - sh)) | (mm >> sh);
    hh = hh >> sh;
    low = hh & 0x7ff;
    ex += sh;
  }
  h = (double)(hh >> 11); // significant bits from a->h
  /* If err=0, we are converting a double value, thus low=0, and the
     conversion is exact. */
  if (err == 0)
    l = 0;
  else if (low < 0x400)
    l = 0.25; // round to zero
  else if (low > 0x400)
    l = 0.75; // round away
  else // low = 0x400
  {
    if (mm == 0 && ll == 0)
      l = 0.5; // middle case
    else
      l = 0.75; // round away
  }
  s = S[a->sgn];
  h = CRM_FMA(l, s, s * h);
  h *= 0x1p-52;
  return h * as_ldexp(1.0, ex - 1);
}

/* Put in r an approximation of 1/A, assuming A is not zero. */
static void inv_tint(tint_t *r, const tint_t *A) {
  tint_t q[1];
  double a = tint_tod(A, 0); // exact
  int subnormal = __builtin_fabs(a) < 0x1p-1022;
  if (subnormal) a *= 0x1p53;
  tint_fromd(r, 1.0 / a); // accurate to about 53 bits
  if (subnormal) r->ex += 53;
  mul_tint(q, A, r);      // approximates a*r
  q->sgn = 1 - q->sgn;    // -a*r
  add_tint(q, &at_ONE, q); // approximates 1-a*r
  mul_tint(q, r, q);      // approximates r*(1-a*r)
  add_tint(r, r, q);
}

/* Put in r an approximation of b/a, assuming a is not zero,
   with relative error bounded by 2^-185.53. */
static void div_tint(tint_t *r, tint_t *b, tint_t *a) {
  tint_t Y[1], Z[1];
  inv_tint(Y, a);      // |Y - 1/a| < 2^-103.9, with Y <= 2
  mul_tint(r, Y, b);   // r approximates b/a
  mul_tint(Z, a, r);   // approximates a*r
  Z->sgn = 1 - Z->sgn; // -a*r
  add_tint(Z, b, Z);   // approximates b-a*r
  mul_tint(Z, Y, Z);   // approximates y*(b-a*r)
  add_tint(r, r, Z);
}

static void div_tint_d(tint_t *r, double b, double a) {
  tint_t A[1], B[1];
  tint_fromd(A, a);
  tint_fromd(B, b);
  div_tint(r, B, A);
}

// PI_H+PI_L approximates pi with error bounded by 2^-108.041
#define PI_H 0x1.921fb54442d18p+1
#define PI_L 0x1.1a62633145c07p-53
// PI_OVER2_H+PI_OVER2_L approximates pi/2 with error bounded by 2^-109.041
#define PI_OVER2_H 0x1.921fb54442d18p+0
#define PI_OVER2_L 0x1.1a62633145c07p-54

/* The polynomials z*P(z) and Q(z) are a type [29,29] rational approximation of atan(z) on [0,1] (relative error
   3.99613e-59), generated by Silviu-Ioan Filip's rminimax (see atan2.c). */
static const tint_t at_P[30] = {
   {.h=0x82703f8b53112ecaull, .m=0x71ce6279d467aa45ull, .l=0x19c9b28466b6fc0ull, .ex=-10, .sgn=0},
   {.h=0xb3cf74b427d53e03ull, .m=0xee590b839e751890ull, .l=0xf2570b12bcb2381aull, .ex=-8, .sgn=0},
   {.h=0xb08498b17b88c39aull, .m=0x11e37821d784d8faull, .l=0x2795b14b84b9d78cull, .ex=-6, .sgn=0},
   {.h=0xfd4baa7bb52b0d83ull, .m=0xb25425beb0a04dc3ull, .l=0x92008d9fb34b68ffull, .ex=-5, .sgn=0},
   {.h=0x96541948b85fb386ull, .m=0xe0b815ace425a859ull, .l=0xbeca17c69bb4f7a0ull, .ex=-3, .sgn=0},
   {.h=0x96aaa5d4baffc590ull, .m=0xf23db783b6e4ce55ull, .l=0x2c54e054d3b69f7eull, .ex=-2, .sgn=0},
   {.h=0x83cd41b5fa862b11ull, .m=0xad8f9d6e3eb9d833ull, .l=0x4ef470d801fa03caull, .ex=-1, .sgn=0},
   {.h=0xcbbc7752197cc106ull, .m=0xbc66cfb3edefa6e3ull, .l=0x568b2f9e4feb8910ull, .ex=-1, .sgn=0},
   {.h=0x8cf8f7c585767042ull, .m=0xcd92a5b9ac13d8c8ull, .l=0x43bd4a023dbe04dull, .ex=0, .sgn=0},
   {.h=0xafdc36d6b36139bfull, .m=0x11df63474e3859d4ull, .l=0x42b30b2c089a2b6cull, .ex=0, .sgn=0},
   {.h=0xc6f8fb1463822519ull, .m=0x2f9f04cf55c10377ull, .l=0x1c44675c6d483606ull, .ex=0, .sgn=0},
   {.h=0xcce79f10f754e315ull, .m=0x91ce47edcbc8a4eeull, .l=0xb2a6f721ac656b42ull, .ex=0, .sgn=0},
   {.h=0xc090384dbd77132eull, .m=0x1dfb4d9a1d595de7ull, .l=0xe506ca899a394f70ull, .ex=0, .sgn=0},
   {.h=0xa556ac9eee25e867ull, .m=0xd84dafa25141d203ull, .l=0xf1c7c2a5156b3ec3ull, .ex=0, .sgn=0},
   {.h=0x81bd2677ddfcbc38ull, .m=0x1df33f27dbb60939ull, .l=0xcb4c2c73286a6c29ull, .ex=0, .sgn=0},
   {.h=0xb9ed12169d72e8d9ull, .m=0xc81d95dcef13c227ull, .l=0x974b95796b93c332ull, .ex=-1, .sgn=0},
   {.h=0xf2df6da875b666faull, .m=0xc29dd3a69c274c65ull, .l=0x83b9260976c8f0c5ull, .ex=-2, .sgn=0},
   {.h=0x902d34d4db910ed8ull, .m=0x6f3ecddfd6af0a9full, .l=0x8e950d7e70a8e9b2ull, .ex=-2, .sgn=0},
   {.h=0x9aefa41961ce1207ull, .m=0xacd0317666753751ull, .l=0x3eaf42a53fcc6534ull, .ex=-3, .sgn=0},
   {.h=0x95db9977c5e6e263ull, .m=0x85367a63fab8a720ull, .l=0xfc2b63bd115998d8ull, .ex=-4, .sgn=0},
   {.h=0x817cb6d8236d5f4dull, .m=0x70c7815f28909d9bull, .l=0xc54e97155d12158ull, .ex=-5, .sgn=0},
   {.h=0xc5eec4228c352098ull, .m=0x789e56be1dee9b67ull, .l=0xba25bda81292ccc1ull, .ex=-7, .sgn=0},
   {.h=0x840c38ccfcb5dc64ull, .m=0xb55a44095bf7f312ull, .l=0x6668b8792d4ecd08ull, .ex=-8, .sgn=0},
   {.h=0x97074af7b286b19eull, .m=0xc20aac21f3130f1dull, .l=0x369e9fdbdd48528aull, .ex=-10, .sgn=0},
   {.h=0x9054011c32d4b7a5ull, .m=0xc68d3c5d525f4af4ull, .l=0xeeb3c98615dee188ull, .ex=-12, .sgn=0},
   {.h=0xdddb4a2eaab2bb15ull, .m=0x753761a8f0e9aa8dull, .l=0x3f20620cd3e075bbull, .ex=-15, .sgn=0},
   {.h=0x80ef9a1b3e59abe5ull, .m=0x18e6afe0651fdf49ull, .l=0xd1c0329e6a702d9dull, .ex=-17, .sgn=0},
   {.h=0xca16dd49cd30854cull, .m=0xbad8ca379401027cull, .l=0x1fc7f47985486f16ull, .ex=-21, .sgn=0},
   {.h=0xa0ba01b8742ba801ull, .m=0xe6dc14a9516d7f04ull, .l=0x1f5303d878905d2full, .ex=-25, .sgn=0},
   {.h=0x9c0440896ce6515cull, .m=0xcf3470fa7f10ac3ull, .l=0xa9dc80682c111a9dull, .ex=-59, .sgn=1},
};

static const tint_t at_Q[30] = {
   {.h=0x82703f8b53112ecaull, .m=0x71ce6279d467aa45ull, .l=0x19c9b28466b6fc0ull, .ex=-10, .sgn=0},
   {.h=0xb3cf74b427d53e03ull, .m=0xee590b839e751890ull, .l=0xf2570b12bcb238cfull, .ex=-8, .sgn=0},
   {.h=0xb33c44af0d43c9e8ull, .m=0xf4426f84614701dbull, .l=0x979e49dc5b858442ull, .ex=-6, .sgn=0},
   {.h=0x8264d256f0bf4d61ull, .m=0xee21431cc0f29764ull, .l=0xce0cc1b593ac9952ull, .ex=-4, .sgn=0},
   {.h=0x9d97c4947687b2eeull, .m=0xef4087c49dde5229ull, .l=0x742bc6e02bfb6df8ull, .ex=-3, .sgn=0},
   {.h=0xa0f888dc7aab949eull, .m=0xf623f19ac413db23ull, .l=0x854744a164f70ecdull, .ex=-2, .sgn=0},
   {.h=0x8fd9c7172ab0828eull, .m=0x1a9f72fadafc3dfbull, .l=0xaf96a180ea297178ull, .ex=-1, .sgn=0},
   {.h=0xe38168b78a51ee15ull, .m=0x604a47815c8091ebull, .l=0x9faaa42312e8eb30ull, .ex=-1, .sgn=0},
   {.h=0xa164ccdbb65ee133ull, .m=0xe623433c5e086402ull, .l=0xcb228afd335a245full, .ex=0, .sgn=0},
   {.h=0xced0c0cbe44fac2full, .m=0xd7c2adfc7c5dda9eull, .l=0xa22b4a311cf5a5b1ull, .ex=0, .sgn=0},
   {.h=0xf0e6660438c90371ull, .m=0x3dca1a0f58f0d943ull, .l=0x8a92b9de68c4488cull, .ex=0, .sgn=0},
   {.h=0x8000000000000000ull, .m=0x0ull, .l=0x0ull, .ex=1, .sgn=0},
   {.h=0xf8ea68f9ad849103ull, .m=0xb257e4bfc606967full, .l=0x818fa2816928c4aaull, .ex=0, .sgn=0},
   {.h=0xddc64eeee3506234ull, .m=0x47a33ea40a2b22e4ull, .l=0xa6a2c129ace2470aull, .ex=0, .sgn=0},
   {.h=0xb52ddfba2d37c8e2ull, .m=0x24551a9b19fa064aull, .l=0x3d78c68b54bc3850ull, .ex=0, .sgn=0},
   {.h=0x87ac113d26b683a1ull, .m=0x4e97756c38785b0bull, .l=0xf75f0a4506931ba8ull, .ex=0, .sgn=0},
   {.h=0xba065070b900f3d5ull, .m=0xe49d8f9f238f1eebull, .l=0x6805d48d67f1dcd9ull, .ex=-1, .sgn=0},
   {.h=0xe902d2a4bfc22441ull, .m=0x945cfe6c83a5b828ull, .l=0x519ebb457f8ccca0ull, .ex=-2, .sgn=0},
   {.h=0x84e405c915f7769bull, .m=0xfaaf34c3c51dd39ull, .l=0xa97fa0ae99382c93ull, .ex=-2, .sgn=0},
   {.h=0x896da46c7e6cebb3ull, .m=0xe0afc0b6db3dbbf5ull, .l=0x61ccff6e78efff4ull, .ex=-3, .sgn=0},
   {.h=0x801a0c1a0dfefc92ull, .m=0xf8e0a97902e08d47ull, .l=0x81898e0b7d8ef0bcull, .ex=-4, .sgn=0},
   {.h=0xd59d088930df07dbull, .m=0xa8cb00021849fbafull, .l=0xf80cc91aa0bddf89ull, .ex=-6, .sgn=0},
   {.h=0x9db56a6984b77231ull, .m=0xcf7c2074e0480959ull, .l=0x3316ecaa6aa4604eull, .ex=-7, .sgn=0},
   {.h=0xcb7450d9d62d2e68ull, .m=0x9787b4265977d004ull, .l=0xba615cee00a841d7ull, .ex=-9, .sgn=0},
   {.h=0xe12a52e02b64b23eull, .m=0x97c9139a8ced716cull, .l=0x70a176ad2b5f16d2ull, .ex=-11, .sgn=0},
   {.h=0xd057b6d0900ed30dull, .m=0x5e04bb17eb879a5eull, .l=0x23ed135b60bea070ull, .ex=-13, .sgn=0},
   {.h=0x9b1f1ca22fef7ae5ull, .m=0x19a687f0a4073eeeull, .l=0x5a9ccbc8c14578bull, .ex=-15, .sgn=0},
   {.h=0xaeba710f053aac3bull, .m=0x30ea5d6fb116f775ull, .l=0x8a9bcfef5698f8f1ull, .ex=-18, .sgn=0},
   {.h=0x84b9ada076cd007dull, .m=0x13e55006073f76b1ull, .l=0x4cf4259968228f3eull, .ex=-21, .sgn=0},
   {.h=0xcca4b9046786937dull, .m=0x233c1e691c127c1full, .l=0xf493e0b7a3de459aull, .ex=-26, .sgn=0},
};

// use a type [29,29] rational approximation of atan(z) for 0 <= z <= 1
static double atan2_accurate(double y, double x) {
  /* First check when t=y/x is small and exact and x > 0, since for
     |t| <= 0x1.d12ed0af1a27fp-27, atan(t) rounds to t (to nearest). */
  double t = y / x, corr;
  int inv, sz, i;
  tint_t z[1], p[1], q[1];
  uint64_t err;

  /* If t is exact and underflows, then atan(y/x) rounds to t for x > 0,
     to pi for y > 0 and x < 0, and to -pi for x, y < 0. */
  if (t == 0) {
    if (x > 0) return t;
    return (y > 0) ? PI_H + PI_L : -PI_H - PI_L;
  }
  corr = CRM_FMA(t, x, -y);
  if (corr == 0 && x > 0) // t is exact
    if (__builtin_fabs(t) <= 0x1.d12ed0af1a27fp-27) {
      if (__builtin_fabs(y) >= 0x1p-915) return CRM_FMA(t, -0x1p-54, t);
      /* Now |y| < 2^-969, since x >= 2^-1074, then t <= 2^105, thus we can
         scale y and t by 2^105, which will ensure t*x-y does not underflow. */
      corr = CRM_FMA(t * 0x1p105, x, -y * 0x1p105);
      if (corr == 0) return CRM_FMA(t, -0x1p-54, t);
    }

  inv = __builtin_fabs(y) > __builtin_fabs(x);
  if (inv)
    div_tint_d(z, x, y);
  else
    div_tint_d(z, y, x);

  /* When |y/x| < 2^-96, x > 0, atan(y/x) rounds to the same value as y/x
     pertubed by a small amount towards zero (here we subtract 2 to z->l). */
  if (inv == 0 && x > 0 && z->ex <= -96) {
    z->l -= 2;
    z->m -= (z->l < 2);
    z->h -= (z->m < 1);
    return tint_tod(z, 1);
  }

  // the rational approximation is only for z > 0, it is not antisymmetric
  sz = (int)z->sgn;
  z->sgn = 0;
  *p = at_P[29];
  *q = at_Q[29];
  for (i = 28; i >= 0; i--) {
    mul_tint(p, p, z);
    mul_tint(q, q, z);
    add_tint(p, p, at_P + i);
    add_tint(q, q, at_Q + i);
  }
  // multiply p by z
  mul_tint(p, p, z);
  // divide p by q
  div_tint(z, p, q);
  err = 662; // error bound in case inv=0 and x > 0
  z->sgn = (uint64_t)sz; // restore sign
  if (inv) {
    // if x/y > 0 thus atan(x/y) > 0 we apply pi/2 - atan(x/y)
    // if x/y < 0 thus atan(x/y) < 0 we apply -pi/2 - atan(x/y)
    if (z->sgn == 0) { // 0 < atan(x/y) < pi/4
      z->sgn = 1;
      add_tint(z, &at_PI2, z);
    } else // -pi/4 < atan(x/y) < 0
    {
      add_tint(z, &at_PI2, z);
      z->sgn = 1;
    }
    err = 524;
  }
  // now -pi/2 < z < pi/2
  // if x is negative we go to the opposite quadrant
  if (x < 0) {
    if (z->sgn == 0) { // 1st quadrant -> 3rd quadrant (subtract pi)
      z->sgn = 1;
      add_tint(z, &at_PI, z);
      z->sgn = 1;
    } else // 4th quadrant -> 2nd quadrant (add pi)
    {
      add_tint(z, &at_PI, z);
    }
    err = 266;
  }
  return tint_tod(z, err);
}

static double fasttwosum(double x, double y, double *e) {
  double s = x + y, z = s - x;
  *e = y - z;
  return s;
}

static double fastsum(double xh, double xl, double yh, double yl, double *e) {
  double sl, sh = fasttwosum(xh, yh, &sl);
  *e = (xl + yl) + sl;
  return sh;
}

static double as_atan2_special(double y0, double x0) {
  b64u64_u iy, ix;
  uint64_t aiy, aix;
  iy.f = y0;
  ix.f = x0;
  aiy = iy.u << 1;
  aix = ix.u << 1;

  if (__builtin_expect(aiy >= 0x7ffull << 53 || aix >= 0x7ffull << 53, 0)) { // NaN or Inf
    if (aiy > 0x7ffull << 53 || aix > 0x7ffull << 53) return y0 + x0;
    // Now neither y nor x is NaN, but at least one is +Inf or -Inf
    if (aiy == 0x7ffull << 53 && aix == 0x7ffull << 53) { // both y and x are +/-Inf
      static const double finf[][2] = {{0x1p-55, 0x1.921fb54442d18p-1}, {0x1p-54, 0x1.2d97c7f3321d2p+1}};
      // atan2 (+/-Inf,-Inf) = +/-3pi/4
      // atan2 (+/-Inf,+Inf) = +/-pi/4
      return __builtin_copysign(finf[ix.u >> 63][1], y0) + __builtin_copysign(finf[ix.u >> 63][0], y0);
    }
    // now only one of y and x is +/-Inf
    if (aix == 0x7ffull << 53) {
      if (x0 < 0) return __builtin_copysign(PI_H, y0) + __builtin_copysign(PI_L, y0);
      // atan2(+/-y,+Inf) = +/-0 for finite y>0
      return __builtin_copysign(0, y0);
    }
    // now y = +/-Inf
    // atan2(+/-Inf,x) = +/-pi/2 for finite x
    return __builtin_copysign(PI_OVER2_H, y0) + __builtin_copysign(PI_OVER2_L, y0);
  }

  if (__builtin_expect(aiy == 0 || aix == 0, 0)) {
    if (aiy == 0 && aix == 0) {
      if (ix.u == 0) // atan2(+/-0, +0) = +/-0
        return y0;
      // atan2(+/-0, -0) = +/-pi
      return (iy.u == 0) ? PI_H + PI_L : -PI_H - PI_L;
    }
    // only one of y and x is zero
    if (aiy == 0) {
      // atan2(+/-0,x) = +/-0 for x>0
      if (x0 > 0) return y0 / x0;
      // atan2(+/-0,x) = +/-pi for x<0
      return (!(iy.u >> 63)) ? PI_H + PI_L : -PI_H - PI_L;
    }
    // now only x is zero
    return (y0 > 0) ? PI_OVER2_H + PI_OVER2_L : -PI_OVER2_H - PI_OVER2_L;
  }
  return 0;
}

double mrbbc_crm_atan2(double y0, double x0) {
  static const double asgn[2] = {0.0, -0.0};
  static const double T2[] = {
    0x0p+0, 0x1p-6, 0x1p-5, 0x1.8p-5, 0x1p-4, 0x1.4p-4, 0x1.8p-4, 0x1.cp-4,
    0x1p-3, 0x1.2p-3, 0x1.4p-3, 0x1.6p-3, 0x1.8p-3, 0x1.ap-3, 0x1.cp-3, 0x1.ep-3,
    0x1p-2, 0x1.1p-2, 0x1.2p-2, 0x1.3p-2, 0x1.4p-2, 0x1.5p-2, 0x1.6p-2, 0x1.7p-2,
    0x1.8p-2, 0x1.9p-2, 0x1.ap-2, 0x1.bp-2, 0x1.cp-2, 0x1.dp-2, 0x1.ep-2, 0x1.fp-2,
    0x1p-1, 0x1.08p-1, 0x1.1p-1, 0x1.18p-1, 0x1.2p-1, 0x1.28p-1, 0x1.3p-1, 0x1.38p-1,
    0x1.4p-1, 0x1.48p-1, 0x1.5p-1, 0x1.58p-1, 0x1.6p-1, 0x1.68p-1, 0x1.7p-1, 0x1.78p-1,
    0x1.8p-1, 0x1.88p-1, 0x1.9p-1, 0x1.98p-1, 0x1.ap-1, 0x1.a8p-1, 0x1.bp-1, 0x1.b8p-1,
    0x1.cp-1, 0x1.c8p-1, 0x1.dp-1, 0x1.d8p-1, 0x1.ep-1, 0x1.e8p-1, 0x1.fp-1, 0x1.f8p-1, 0x1p+0};
  static const double f2[][2] = {
    {0x0p+0, 0x0p+0}, {-0x1.95220c39d4dffp-53, 0x1.fff555bbb73p-7},
    {0x1.2542779d776dep-53, 0x1.ffd55bba976p-6}, {-0x1.6061bbe3de53cp-53, 0x1.7fb818430da4p-5},
    {-0x1.639269b0da47ep-53, 0x1.ff55bb72cfep-5}, {-0x1.4a7663af440f7p-55, 0x1.3f59f0e7c55ap-4},
    {0x1.d1824d59f9e13p-53, 0x1.7ee182602f1p-4}, {0x1.bef71e5340b31p-55, 0x1.be39ebe6f07cp-4},
    {0x1.b8cb225e627dp-53, 0x1.fd5ba9aac2f6p-4}, {0x1.b92de9bac94c2p-53, 0x1.1e1fafb04372p-3},
    {-0x1.d3cb89e62dafdp-54, 0x1.3d6eee8c6627p-3}, {-0x1.882a55960087ap-53, 0x1.5c9811e3ec27p-3},
    {0x1.1347b0b4f881dp-54, 0x1.7b97b4bce5bp-3}, {0x1.873d8079ed0d2p-53, 0x1.9a6a8e96c862p-3},
    {0x1.022f621a5c1cbp-54, 0x1.b90d7529260ap-3}, {0x1.9c648d1534598p-53, 0x1.d77d5df20573p-3},
    {-0x1.4ea9238610a08p-54, 0x1.f5b75f92c80ep-3}, {0x1.2c5c8e721970dp-53, 0x1.09dc597d8636p-2},
    {0x1.30ca4748b1bf9p-57, 0x1.18bf5a30bf178p-2}, {-0x1.20ef9ba6dbf9p-53, 0x1.278372057ef48p-2},
    {0x1.e69c5abb498d2p-53, 0x1.362773707ebc8p-2}, {0x1.a8a86f0ea9311p-54, 0x1.44aa436c2af08p-2},
    {0x1.db5336feef7fp-54, 0x1.530ad9951cd48p-2}, {0x1.9636a3aa3b84p-54, 0x1.614840309cfep-2},
    {0x1.1ce2a8c848b74p-55, 0x1.6f61941e4defp-2}, {-0x1.4b1bbd1ea6db3p-55, 0x1.7d5604b63b3f8p-2},
    {-0x1.4925e8b916e0bp-53, 0x1.8b24d394a1b28p-2}, {0x1.9e6c988fd0a77p-56, 0x1.98cd5454d6b18p-2},
    {-0x1.a49bd836a17p-53, 0x1.a64eec3cc24p-2}, {-0x1.ca3cf09c6b5f8p-53, 0x1.b3a911da65c7p-2},
    {-0x1.cc1ce70934c34p-56, 0x1.c0db4c94ec9fp-2}, {0x1.2e982ddf3872ap-55, 0x1.cde53432c135p-2},
    {-0x1.2ea406ee84d0fp-55, 0x1.dac670561bb5p-2}, {-0x1.de35847c81979p-53, 0x1.e77eb7f175a38p-2},
    {-0x1.a3992dc382a23p-57, 0x1.f40dd0b541418p-2}, {-0x1.b32c949c9d593p-55, 0x1.0039c73c1a40cp-1},
    {-0x1.d5b495f6349e6p-56, 0x1.0657e94db30dp-1}, {-0x1.f34582f6255fep-53, 0x1.0c6145b5b43dcp-1},
    {0x1.ed42511e3f11dp-54, 0x1.1255d9bfbd2a8p-1}, {-0x1.1cef189ff9e7fp-54, 0x1.1835a88be7c14p-1},
    {-0x1.928df287a668fp-58, 0x1.1e00babdefeb4p-1}, {-0x1.e3bde360c7ddbp-53, 0x1.23b71e2cc9e6cp-1},
    {0x1.bd86313ce4fdep-54, 0x1.2958e59308e3p-1}, {-0x1.8e8a85803cc1dp-53, 0x1.2ee628406cbccp-1},
    {-0x1.77ef7641c777fp-54, 0x1.345f01cce37bcp-1}, {0x1.b73ef3389d02fp-53, 0x1.39c391cd41718p-1},
    {0x1.ecf8b492644fp-56, 0x1.3f13fb89e96f4p-1}, {0x1.c1125fd3810c7p-53, 0x1.445065b795b54p-1},
    {0x1.2483350fe548bp-53, 0x1.4978fa3269eep-1}, {0x1.4a33dbeb3796cp-55, 0x1.4e8de5bb6ec04p-1},
    {-0x1.46edd2af69483p-53, 0x1.538f57b89062p-1}, {-0x1.2bcb93b18b52ap-53, 0x1.587d81f732fbcp-1},
    {0x1.0028e4bc5e7cap-57, 0x1.5d58987169b18p-1}, {0x1.ed487acaf1174p-53, 0x1.6220d115d7b8cp-1},
    {-0x1.2dd4dfd7d1777p-53, 0x1.66d663923e088p-1}, {0x1.2bfe3cf3b9d79p-54, 0x1.6b798920b3d98p-1},
    {-0x1.8c34d25aadef6p-56, 0x1.700a7c5784634p-1}, {-0x1.f426acf4d3bdbp-54, 0x1.748978fba8e1p-1},
    {-0x1.afe57dd9ff23p-53, 0x1.78f6bbd5d316p-1}, {-0x1.54fbef0e862abp-54, 0x1.7d528289fa094p-1},
    {0x1.90227758b11bap-54, 0x1.819d0b7158a4cp-1}, {0x1.16b66e7fc8b8cp-53, 0x1.85d69576cc2c4p-1},
    {-0x1.55b9a5e177a1bp-55, 0x1.89ff5ff57f1f8p-1}, {0x1.c27cfaa9f7a14p-53, 0x1.8e17aa99cc05cp-1},
    {0x1.1a62633145c07p-55, 0x1.921fb54442d18p-1}};
  static const double O[8][2] = {
    {0,0}, {0x1.921fb54442d18p+0,0x1.1a62633145c07p-54},
    {0,0}, {-0x1.921fb54442d18p+0,-0x1.1a62633145c07p-54},
    {0x1.921fb54442d18p+1,0x1.1a62633145c07p-53}, {0x1.921fb54442d18p+0,0x1.1a62633145c07p-54},
    {-0x1.921fb54442d18p+1,-0x1.1a62633145c07p-53}, {-0x1.921fb54442d18p+0,-0x1.1a62633145c07p-54}};
  static const double b[] = {-0x1.55555555554d2p-2, 0x1.999999860e1cap-3, -0x1.248ad469844a1p-3};
  b64u64_u iy, ix, sgn, jj;
  uint64_t aiy, aix, sy, sx, GT, dxy, kw;
  int64_t jt;
  double ax, ay, x, y, fh, fl, t0, zn, zd, z, z2, dz, eps, rh, rl, lb, ub;
  iy.f = y0;
  ix.f = x0;
  aiy = iy.u & 0x7fffffffffffffffull;
  if (__builtin_expect(aiy == 0 || aiy >= 0x7ffull << 52, 0)) return as_atan2_special(y0, x0);
  aix = ix.u & 0x7fffffffffffffffull;
  if (__builtin_expect(aix == 0 || aix >= 0x7ffull << 52, 0)) return as_atan2_special(y0, x0);
  ax = __builtin_fabs(x0);
  ay = __builtin_fabs(y0);
  x = ax > ay ? ax : ay;
  y = ax > ay ? ay : ax;
  sy = iy.u >> 63;
  sx = ix.u >> 63;
  GT = aix < aiy;
  dxy = (aix - aiy) ^ -GT;
  if (__builtin_expect(dxy >= 53ull << 52, 0)) return atan2_accurate(y0, x0);
  sgn.f = asgn[GT ^ sx ^ sy];
  kw = sx << 2 | sy << 1 | GT;
  jj.f = y / x + (2 + 1 / 128.);
  jt = (int64_t)((jj.u >> (52 - 7)) & 127);
  fh = f2[jt][1] * __builtin_copysign(1, sgn.f);
  fl = f2[jt][0] * __builtin_copysign(1, sgn.f);
  fh += O[kw][0];
  fl += O[kw][1];
  if (__builtin_expect(x < 0x1p-920, 0)) {
    x *= 0x1p920;
    y *= 0x1p920;
  }
  if (__builtin_expect(x > 0x1p1022, 0)) {
    if (__builtin_expect(jt != 0, 1)) {
      x *= 0x1p-1;
      y *= 0x1p-1;
    }
  }
  t0 = T2[jt];
  zn = CRM_FMA(-t0, x, y);
  zd = CRM_FMA(t0, y, x);
  z = zn / zd;
  z2 = z * z;
  z *= __builtin_copysign(1, sgn.f);
  dz = (z * z2) * (b[0] + z2 * (b[1] + z2 * b[2]));
  // this bound is obtained with 1.1e10 random argument pairs in the roundup mode;
  // the obtained maximal difference is increased by 2.5% for safety
  eps = __builtin_fabs(z) * 0x1.051p-51 + 0x1p-90;
  rh = fasttwosum(fh, z, &z);
  rl = (fl + dz) + z;
  lb = rh + (rl - eps);
  ub = rh + (rl + eps);
  if (lb != ub) {
    static const double b2[] = {-0x1.5555555555555p-2, 0x1.999999999755ep-3, -0x1.24924883596f8p-3,
                                0x1.c6f7d73531bc2p-4};
    double dh = y * t0, dl = CRM_FMA(y, t0, -dh), e, rdh, nh, nl, dt, y1, zh, zl;
    dh = fasttwosum(x, dh, &e);
    rdh = 1 / dh;
    dl += e;
    nh = x * t0;
    nl = CRM_FMA(x, t0, -nh);
    dt = y - nh;
    y1 = dt + nh;
    if (__builtin_expect(y1 == y, 1)) {
      nh = fasttwosum(dt, -nl, &nl);
    } else {
      nh = fasttwosum(dt, (y - y1) - nl, &nl);
    }
    zh = nh * rdh;
    z2 = zh * zh;
    zl = rdh * (CRM_FMA(dh, -zh, nh) + (nl - (nh * rdh) * dl));
    zl += zh * z2 * ((b2[0] + z2 * b2[1]) + (z2 * z2) * (b2[2] + z2 * b2[3]));
    zh *= __builtin_copysign(1, sgn.f);
    zl *= __builtin_copysign(1, sgn.f);
    eps = 0x1.4p-50 * (__builtin_fabs(zh) * z2 + 0x1p-51);
    fh = fastsum(fh, fl, zh, zl, &fl);
    lb = fh + (fl - eps);
    ub = fh + (fl + eps);
    if (lb != ub) return atan2_accurate(y0, x0);
  }
  return ub;
}

/* ---- hypot: CORE-MATH src/binary64/hypot/hypot.c ---- */

/* This routine deals with the case where both x and y are subnormal.
   a is the encoding of x, and b is the encoding of y.
   We assume x >= y > 0 thus 2^52 > a >= b > 0. */
static double as_hypot_denorm(uint64_t a, uint64_t b) {
  double af = (double)(int64_t)a, bf = (double)(int64_t)b;
  uint64_t rm;
  int64_t tm, D;
  int rb, sb;
  b64u64_u xi;
  // af and bf are x and y multiplied by 2^1074, thus integers
  a <<= 1;
  b <<= 1;
  rm = (uint64_t)sqrt(af * af + bf * bf);
  tm = (int64_t)(rm << 1);
  D = (int64_t)(a * a + b * b - (uint64_t)tm * (uint64_t)tm);
  // D = a^2+b^2 - tm^2
  while (D > 2 * tm) { // tm too small
    D -= 2 * tm + 1;   // (tm+1)^2 = tm^2 + 2*tm + 1
    tm++;
  }
  while (D < 0) {    // tm too large
    D += 2 * tm - 1; // (tm-1)^2 = tm^2 - 2*tm + 1
    tm--;
  }
  // tm = floor(sqrt(a^2+b^2)) and 0 <= D = a^2+b^2 - tm^2 < 2*tm+1
  rb = (int)(tm & 1); // round bit for rm
  sb = D != 0;        // sticky bit for rm
  rm = (uint64_t)tm >> 1; // truncate the low bit
  if (__builtin_expect(sb, 1)) // non-exact case: round to nearest
    rm += (uint64_t)rb;
  xi.u = rm;
  return xi.f;
}

/* Here the square root is refined by Newton iterations: x^2+y^2 is exact
   and fits in a 128-bit integer, so the approximation is squared (which
   also fits in a 128-bit integer), compared and adjusted if necessary using
   the exact value of x^2+y^2. */
static double as_hypot_hard(double x, double y) {
  b64u64_u xi, yi, ri;
  uint64_t bm, lm, rm, m2;
  int be, le, re, de, ls, k, i;
  const int bs = 2;
  int64_t D, e;
  xi.f = x;
  yi.f = y;
  bm = (xi.u & (~0ull >> 12)) | 1ull << 52;
  lm = (yi.u & (~0ull >> 12)) | 1ull << 52;
  be = (int)(xi.u >> 52);
  le = (int)(yi.u >> 52);
  ri.f = sqrt(x * x + y * y);
  rm = (ri.u & (~0ull >> 12));
  re = (int)(ri.u >> 52) - 0x3ff;
  rm |= 1ull << 52;
  for (i = 0; i < 3; i++) {
    if (__builtin_expect(rm == 1ull << 52, 1)) {
      rm = ~0ull >> 11;
      re--;
    } else
      rm--;
  }
  bm <<= bs;
  m2 = bm * bm;
  de = be - le;
  ls = bs - de;
  if (__builtin_expect(ls >= 0, 1)) {
    lm <<= ls;
    m2 += lm * lm;
  } else {
    crm_u128 lm2 = u128_mul(lm, lm);
    unsigned s;
    ls *= 2;
    s = (unsigned)-ls; // the shift by -ls (below 64)
    m2 += u128_shr(lm2, s).lo;
    m2 |= (lm2.lo & ((1ull << s) - 1)) != 0;
  }
  k = bs + re;
  do {
    uint64_t tm, rm2;
    rm += 1 + (rm >= (1ull << 53));
    tm = rm << k;
    rm2 = tm * tm;
    D = (int64_t)(m2 - rm2);
  } while (D > 0);
  if (D != 0) { // round to nearest
    uint64_t tm = (rm << k) - (1ull << (k - (rm <= (1ull << 53))));
    D = (int64_t)(m2 - tm * tm);
    if (__builtin_expect(D != 0, 1))
      rm += (uint64_t)(D >> 63);
    else
      rm -= rm & (1ull << (1 - (rm <= (1ull << 53))));
  }
  if (rm >= (1ull << 53)) {
    rm >>= 1;
    re++;
  }

  e = be - 1 + re;
  xi.u = ((uint64_t)e << 52) + rm;
  return xi.f;
}

double mrbbc_crm_hypot(double x, double y) {
  b64u64_u xi, yi, xd, yd, thd, tld;
  uint64_t emsk = 0x7ffull << 52, ex, ey, de, aidr, mid, midm;
  int64_t off;
  double u, v, x2, dx2, y2, dy2, r2, ir2, dr2, th, rsqrt, dz, tl;
  xi.f = x;
  yi.f = y;
  ex = xi.u & emsk;
  ey = yi.u & emsk;
  /* emsk corresponds to the upper bits of NaN and Inf (apart the sign bit) */
  x = __builtin_fabs(x);
  y = __builtin_fabs(y);
  if (__builtin_expect(ex == emsk || ey == emsk, 0)) {
    /* Either x or y is NaN or Inf */
    uint64_t wx = xi.u << 1, wy = yi.u << 1, wm = emsk << 1;
    int ninf = (wx == wm) ^ (wy == wm);
    int nqnn = ((wx >> 52) == 0xfff) ^ ((wy >> 52) == 0xfff);
    /* IEEE 754 says that hypot(+/-Inf,qNaN)=hypot(qNaN,+/-Inf)=+Inf. */
    if (ninf && nqnn) return (wx == wm) ? x * x : y * y;
    return x + y; /* inf, nan */
  }
  u = x > y ? x : y;
  v = x > y ? y : x;
  xd.f = u;
  yd.f = v;
  ey = yd.u;
  if (__builtin_expect(!(ey >> 52), 0)) { // y is subnormal
    int nz;
    b64u64_u t;
    if (!ey) return xd.f;
    ex = xd.u;
    if (__builtin_expect(!(ex >> 52), 0)) // x is subnormal too
      return as_hypot_denorm(ex, ey);
    nz = __builtin_clzll(ey);
    ey <<= nz - 11;
    ey &= ~0ull >> 12;
    ey -= (uint64_t)(nz - 12ll) << 52;
    t.u = ey;
    yd.f = t.f;
  }
  de = xd.u - yd.u;
  if (__builtin_expect(de > (27ull << 52), 0)) return CRM_FMA(0x1p-27, v, u);
  off = (int64_t)((0x3ffull << 52) - (xd.u & emsk));
  xd.u += (uint64_t)off;
  yd.u += (uint64_t)off;
  x = xd.f;
  y = yd.f;
  x2 = x * x;
  dx2 = CRM_FMA(x, x, -x2);
  y2 = y * y;
  dy2 = CRM_FMA(y, y, -y2);
  r2 = x2 + y2;
  ir2 = 0.5 / r2;
  dr2 = ((x2 - r2) + y2) + (dx2 + dy2);
  th = sqrt(r2);
  rsqrt = th * ir2;
  dz = dr2 - CRM_FMA(th, th, -r2);
  tl = rsqrt * dz;
  th = fasttwosum(th, tl, &tl);
  thd.f = th;
  tld.f = __builtin_fabs(tl);
  ex = thd.u;
  ey = tld.u;
  ex &= 0x7ffull << 52;
  aidr = ey + (0x3feull << 52) - ex;
  mid = (aidr - 0x3c90000000000000ull + 16) >> 5;
  midm = (aidr - 0x3c80000000000000ull + 16) >> 5;
  if (__builtin_expect(mid == 0 || midm == 0 || aidr < 0x39b0000000000000ull || aidr > 0x3c9fffffffffff80ull, 0))
    thd.f = as_hypot_hard(x, y);
  thd.u -= (uint64_t)off;
  if (__builtin_expect(thd.u >= (0x7ffull << 52), 0)) return 0x1.fffffffffffffp1023 * 2.0; // overflow
  return thd.f;
}

/* ---- pow: musl 1.2.5 src/math/pow.c, pow_data.c and exp_data.c (Arm's optimized-routines pow) ---- */

/* The multiply-adds below are those GCC contracts (-ffp-contract=fast) in glibc's x86-64 FMA build of this code. */

#define POW_LOG_TABLE_BITS 7
#define POW_N (1 << POW_LOG_TABLE_BITS)
#define POW_OFF 0x3fe6955500000000ull
#define EXP_TABLE_BITS 7
#define EXP_N (1 << EXP_TABLE_BITS)

static const double pow_ln2hi = 0x1.62e42fefa3800p-1, pow_ln2lo = 0x1.ef35793c76730p-45;
/* Coefficients are scaled to match the scaling during evaluation. */
static const double pow_poly[7] = {
    -0x1p-1,
    0x1.555555555556p-2 * -2,
    -0x1.0000000000006p-2 * -2,
    0x1.999999959554ep-3 * 4,
    -0x1.555555529a47ap-3 * 4,
    0x1.2495b9b4845e9p-3 * -8,
    -0x1.0002b8b263fc3p-3 * -8,
};
/* invc = 1/c, logc = round(0x1p43*log(c))/0x1p43, logctail = (double)(log(c) - logc) */
static const struct { double invc, logc, logctail; } pow_tab[POW_N] = {
#define A(a, b, c) {a, b, c},
A(0x1.6a00000000000p+0, -0x1.62c82f2b9c800p-2, 0x1.ab42428375680p-48)
A(0x1.6800000000000p+0, -0x1.5d1bdbf580800p-2, -0x1.ca508d8e0f720p-46)
A(0x1.6600000000000p+0, -0x1.5767717455800p-2, -0x1.362a4d5b6506dp-45)
A(0x1.6400000000000p+0, -0x1.51aad872df800p-2, -0x1.684e49eb067d5p-49)
A(0x1.6200000000000p+0, -0x1.4be5f95777800p-2, -0x1.41b6993293ee0p-47)
A(0x1.6000000000000p+0, -0x1.4618bc21c6000p-2, 0x1.3d82f484c84ccp-46)
A(0x1.5e00000000000p+0, -0x1.404308686a800p-2, 0x1.c42f3ed820b3ap-50)
A(0x1.5c00000000000p+0, -0x1.3a64c55694800p-2, 0x1.0b1c686519460p-45)
A(0x1.5a00000000000p+0, -0x1.347dd9a988000p-2, 0x1.5594dd4c58092p-45)
A(0x1.5800000000000p+0, -0x1.2e8e2bae12000p-2, 0x1.67b1e99b72bd8p-45)
A(0x1.5600000000000p+0, -0x1.2895a13de8800p-2, 0x1.5ca14b6cfb03fp-46)
A(0x1.5600000000000p+0, -0x1.2895a13de8800p-2, 0x1.5ca14b6cfb03fp-46)
A(0x1.5400000000000p+0, -0x1.22941fbcf7800p-2, -0x1.65a242853da76p-46)
A(0x1.5200000000000p+0, -0x1.1c898c1699800p-2, -0x1.fafbc68e75404p-46)
A(0x1.5000000000000p+0, -0x1.1675cababa800p-2, 0x1.f1fc63382a8f0p-46)
A(0x1.4e00000000000p+0, -0x1.1058bf9ae4800p-2, -0x1.6a8c4fd055a66p-45)
A(0x1.4c00000000000p+0, -0x1.0a324e2739000p-2, -0x1.c6bee7ef4030ep-47)
A(0x1.4a00000000000p+0, -0x1.0402594b4d000p-2, -0x1.036b89ef42d7fp-48)
A(0x1.4a00000000000p+0, -0x1.0402594b4d000p-2, -0x1.036b89ef42d7fp-48)
A(0x1.4800000000000p+0, -0x1.fb9186d5e4000p-3, 0x1.d572aab993c87p-47)
A(0x1.4600000000000p+0, -0x1.ef0adcbdc6000p-3, 0x1.b26b79c86af24p-45)
A(0x1.4400000000000p+0, -0x1.e27076e2af000p-3, -0x1.72f4f543fff10p-46)
A(0x1.4200000000000p+0, -0x1.d5c216b4fc000p-3, 0x1.1ba91bbca681bp-45)
A(0x1.4000000000000p+0, -0x1.c8ff7c79aa000p-3, 0x1.7794f689f8434p-45)
A(0x1.4000000000000p+0, -0x1.c8ff7c79aa000p-3, 0x1.7794f689f8434p-45)
A(0x1.3e00000000000p+0, -0x1.bc286742d9000p-3, 0x1.94eb0318bb78fp-46)
A(0x1.3c00000000000p+0, -0x1.af3c94e80c000p-3, 0x1.a4e633fcd9066p-52)
A(0x1.3a00000000000p+0, -0x1.a23bc1fe2b000p-3, -0x1.58c64dc46c1eap-45)
A(0x1.3a00000000000p+0, -0x1.a23bc1fe2b000p-3, -0x1.58c64dc46c1eap-45)
A(0x1.3800000000000p+0, -0x1.9525a9cf45000p-3, -0x1.ad1d904c1d4e3p-45)
A(0x1.3600000000000p+0, -0x1.87fa06520d000p-3, 0x1.bbdbf7fdbfa09p-45)
A(0x1.3400000000000p+0, -0x1.7ab890210e000p-3, 0x1.bdb9072534a58p-45)
A(0x1.3400000000000p+0, -0x1.7ab890210e000p-3, 0x1.bdb9072534a58p-45)
A(0x1.3200000000000p+0, -0x1.6d60fe719d000p-3, -0x1.0e46aa3b2e266p-46)
A(0x1.3000000000000p+0, -0x1.5ff3070a79000p-3, -0x1.e9e439f105039p-46)
A(0x1.3000000000000p+0, -0x1.5ff3070a79000p-3, -0x1.e9e439f105039p-46)
A(0x1.2e00000000000p+0, -0x1.526e5e3a1b000p-3, -0x1.0de8b90075b8fp-45)
A(0x1.2c00000000000p+0, -0x1.44d2b6ccb8000p-3, 0x1.70cc16135783cp-46)
A(0x1.2c00000000000p+0, -0x1.44d2b6ccb8000p-3, 0x1.70cc16135783cp-46)
A(0x1.2a00000000000p+0, -0x1.371fc201e9000p-3, 0x1.178864d27543ap-48)
A(0x1.2800000000000p+0, -0x1.29552f81ff000p-3, -0x1.48d301771c408p-45)
A(0x1.2600000000000p+0, -0x1.1b72ad52f6000p-3, -0x1.e80a41811a396p-45)
A(0x1.2600000000000p+0, -0x1.1b72ad52f6000p-3, -0x1.e80a41811a396p-45)
A(0x1.2400000000000p+0, -0x1.0d77e7cd09000p-3, 0x1.a699688e85bf4p-47)
A(0x1.2400000000000p+0, -0x1.0d77e7cd09000p-3, 0x1.a699688e85bf4p-47)
A(0x1.2200000000000p+0, -0x1.fec9131dbe000p-4, -0x1.575545ca333f2p-45)
A(0x1.2000000000000p+0, -0x1.e27076e2b0000p-4, 0x1.a342c2af0003cp-45)
A(0x1.2000000000000p+0, -0x1.e27076e2b0000p-4, 0x1.a342c2af0003cp-45)
A(0x1.1e00000000000p+0, -0x1.c5e548f5bc000p-4, -0x1.d0c57585fbe06p-46)
A(0x1.1c00000000000p+0, -0x1.a926d3a4ae000p-4, 0x1.53935e85baac8p-45)
A(0x1.1c00000000000p+0, -0x1.a926d3a4ae000p-4, 0x1.53935e85baac8p-45)
A(0x1.1a00000000000p+0, -0x1.8c345d631a000p-4, 0x1.37c294d2f5668p-46)
A(0x1.1a00000000000p+0, -0x1.8c345d631a000p-4, 0x1.37c294d2f5668p-46)
A(0x1.1800000000000p+0, -0x1.6f0d28ae56000p-4, -0x1.69737c93373dap-45)
A(0x1.1600000000000p+0, -0x1.51b073f062000p-4, 0x1.f025b61c65e57p-46)
A(0x1.1600000000000p+0, -0x1.51b073f062000p-4, 0x1.f025b61c65e57p-46)
A(0x1.1400000000000p+0, -0x1.341d7961be000p-4, 0x1.c5edaccf913dfp-45)
A(0x1.1400000000000p+0, -0x1.341d7961be000p-4, 0x1.c5edaccf913dfp-45)
A(0x1.1200000000000p+0, -0x1.16536eea38000p-4, 0x1.47c5e768fa309p-46)
A(0x1.1000000000000p+0, -0x1.f0a30c0118000p-5, 0x1.d599e83368e91p-45)
A(0x1.1000000000000p+0, -0x1.f0a30c0118000p-5, 0x1.d599e83368e91p-45)
A(0x1.0e00000000000p+0, -0x1.b42dd71198000p-5, 0x1.c827ae5d6704cp-46)
A(0x1.0e00000000000p+0, -0x1.b42dd71198000p-5, 0x1.c827ae5d6704cp-46)
A(0x1.0c00000000000p+0, -0x1.77458f632c000p-5, -0x1.cfc4634f2a1eep-45)
A(0x1.0c00000000000p+0, -0x1.77458f632c000p-5, -0x1.cfc4634f2a1eep-45)
A(0x1.0a00000000000p+0, -0x1.39e87b9fec000p-5, 0x1.502b7f526feaap-48)
A(0x1.0a00000000000p+0, -0x1.39e87b9fec000p-5, 0x1.502b7f526feaap-48)
A(0x1.0800000000000p+0, -0x1.f829b0e780000p-6, -0x1.980267c7e09e4p-45)
A(0x1.0800000000000p+0, -0x1.f829b0e780000p-6, -0x1.980267c7e09e4p-45)
A(0x1.0600000000000p+0, -0x1.7b91b07d58000p-6, -0x1.88d5493faa639p-45)
A(0x1.0400000000000p+0, -0x1.fc0a8b0fc0000p-7, -0x1.f1e7cf6d3a69cp-50)
A(0x1.0400000000000p+0, -0x1.fc0a8b0fc0000p-7, -0x1.f1e7cf6d3a69cp-50)
A(0x1.0200000000000p+0, -0x1.fe02a6b100000p-8, -0x1.9e23f0dda40e4p-46)
A(0x1.0200000000000p+0, -0x1.fe02a6b100000p-8, -0x1.9e23f0dda40e4p-46)
A(0x1.0000000000000p+0, 0x0.0000000000000p+0, 0x0.0000000000000p+0)
A(0x1.0000000000000p+0, 0x0.0000000000000p+0, 0x0.0000000000000p+0)
A(0x1.fc00000000000p-1, 0x1.0101575890000p-7, -0x1.0c76b999d2be8p-46)
A(0x1.f800000000000p-1, 0x1.0205658938000p-6, -0x1.3dc5b06e2f7d2p-45)
A(0x1.f400000000000p-1, 0x1.8492528c90000p-6, -0x1.aa0ba325a0c34p-45)
A(0x1.f000000000000p-1, 0x1.0415d89e74000p-5, 0x1.111c05cf1d753p-47)
A(0x1.ec00000000000p-1, 0x1.466aed42e0000p-5, -0x1.c167375bdfd28p-45)
A(0x1.e800000000000p-1, 0x1.894aa149fc000p-5, -0x1.97995d05a267dp-46)
A(0x1.e400000000000p-1, 0x1.ccb73cdddc000p-5, -0x1.a68f247d82807p-46)
A(0x1.e200000000000p-1, 0x1.eea31c006c000p-5, -0x1.e113e4fc93b7bp-47)
A(0x1.de00000000000p-1, 0x1.1973bd1466000p-4, -0x1.5325d560d9e9bp-45)
A(0x1.da00000000000p-1, 0x1.3bdf5a7d1e000p-4, 0x1.cc85ea5db4ed7p-45)
A(0x1.d600000000000p-1, 0x1.5e95a4d97a000p-4, -0x1.c69063c5d1d1ep-45)
A(0x1.d400000000000p-1, 0x1.700d30aeac000p-4, 0x1.c1e8da99ded32p-49)
A(0x1.d000000000000p-1, 0x1.9335e5d594000p-4, 0x1.3115c3abd47dap-45)
A(0x1.cc00000000000p-1, 0x1.b6ac88dad6000p-4, -0x1.390802bf768e5p-46)
A(0x1.ca00000000000p-1, 0x1.c885801bc4000p-4, 0x1.646d1c65aacd3p-45)
A(0x1.c600000000000p-1, 0x1.ec739830a2000p-4, -0x1.dc068afe645e0p-45)
A(0x1.c400000000000p-1, 0x1.fe89139dbe000p-4, -0x1.534d64fa10afdp-45)
A(0x1.c000000000000p-1, 0x1.1178e8227e000p-3, 0x1.1ef78ce2d07f2p-45)
A(0x1.be00000000000p-1, 0x1.1aa2b7e23f000p-3, 0x1.ca78e44389934p-45)
A(0x1.ba00000000000p-1, 0x1.2d1610c868000p-3, 0x1.39d6ccb81b4a1p-47)
A(0x1.b800000000000p-1, 0x1.365fcb0159000p-3, 0x1.62fa8234b7289p-51)
A(0x1.b400000000000p-1, 0x1.4913d8333b000p-3, 0x1.5837954fdb678p-45)
A(0x1.b200000000000p-1, 0x1.527e5e4a1b000p-3, 0x1.633e8e5697dc7p-45)
A(0x1.ae00000000000p-1, 0x1.6574ebe8c1000p-3, 0x1.9cf8b2c3c2e78p-46)
A(0x1.ac00000000000p-1, 0x1.6f0128b757000p-3, -0x1.5118de59c21e1p-45)
A(0x1.aa00000000000p-1, 0x1.7898d85445000p-3, -0x1.c661070914305p-46)
A(0x1.a600000000000p-1, 0x1.8beafeb390000p-3, -0x1.73d54aae92cd1p-47)
A(0x1.a400000000000p-1, 0x1.95a5adcf70000p-3, 0x1.7f22858a0ff6fp-47)
A(0x1.a000000000000p-1, 0x1.a93ed3c8ae000p-3, -0x1.8724350562169p-45)
A(0x1.9e00000000000p-1, 0x1.b31d8575bd000p-3, -0x1.c358d4eace1aap-47)
A(0x1.9c00000000000p-1, 0x1.bd087383be000p-3, -0x1.d4bc4595412b6p-45)
A(0x1.9a00000000000p-1, 0x1.c6ffbc6f01000p-3, -0x1.1ec72c5962bd2p-48)
A(0x1.9600000000000p-1, 0x1.db13db0d49000p-3, -0x1.aff2af715b035p-45)
A(0x1.9400000000000p-1, 0x1.e530effe71000p-3, 0x1.212276041f430p-51)
A(0x1.9200000000000p-1, 0x1.ef5ade4dd0000p-3, -0x1.a211565bb8e11p-51)
A(0x1.9000000000000p-1, 0x1.f991c6cb3b000p-3, 0x1.bcbecca0cdf30p-46)
A(0x1.8c00000000000p-1, 0x1.07138604d5800p-2, 0x1.89cdb16ed4e91p-48)
A(0x1.8a00000000000p-1, 0x1.0c42d67616000p-2, 0x1.7188b163ceae9p-45)
A(0x1.8800000000000p-1, 0x1.1178e8227e800p-2, -0x1.c210e63a5f01cp-45)
A(0x1.8600000000000p-1, 0x1.16b5ccbacf800p-2, 0x1.b9acdf7a51681p-45)
A(0x1.8400000000000p-1, 0x1.1bf99635a6800p-2, 0x1.ca6ed5147bdb7p-45)
A(0x1.8200000000000p-1, 0x1.214456d0eb800p-2, 0x1.a87deba46baeap-47)
A(0x1.7e00000000000p-1, 0x1.2bef07cdc9000p-2, 0x1.a9cfa4a5004f4p-45)
A(0x1.7c00000000000p-1, 0x1.314f1e1d36000p-2, -0x1.8e27ad3213cb8p-45)
A(0x1.7a00000000000p-1, 0x1.36b6776be1000p-2, 0x1.16ecdb0f177c8p-46)
A(0x1.7800000000000p-1, 0x1.3c25277333000p-2, 0x1.83b54b606bd5cp-46)
A(0x1.7600000000000p-1, 0x1.419b423d5e800p-2, 0x1.8e436ec90e09dp-47)
A(0x1.7400000000000p-1, 0x1.4718dc271c800p-2, -0x1.f27ce0967d675p-45)
A(0x1.7200000000000p-1, 0x1.4c9e09e173000p-2, -0x1.e20891b0ad8a4p-45)
A(0x1.7000000000000p-1, 0x1.522ae0738a000p-2, 0x1.ebe708164c759p-45)
A(0x1.6e00000000000p-1, 0x1.57bf753c8d000p-2, 0x1.fadedee5d40efp-46)
A(0x1.6c00000000000p-1, 0x1.5d5bddf596000p-2, -0x1.a0b2a08a465dcp-47)
#undef A
};

static const double exp_invln2N = 0x1.71547652b82fep0 * EXP_N, exp_negln2hiN = -0x1.62e42fefa0000p-8,
                    exp_negln2loN = -0x1.cf79abc9e3b3ap-47, exp_shift = 0x1.8p52;
static const double exp_poly[4] = {
    0x1.ffffffffffdbdp-2,
    0x1.555555555543cp-3,
    0x1.55555cf172b91p-5,
    0x1.1111167a4d017p-7,
};
/* 2^(k/N) ~= H[k]*(1 + T[k]) for int k in [0,N): tab[2*k] = asuint64(T[k]), tab[2*k+1] = asuint64(H[k]) - (k << 52)/N */
static const uint64_t exp_tab[2 * EXP_N] = {
    0x0ull, 0x3ff0000000000000ull, 0x3c9b3b4f1a88bf6eull, 0x3feff63da9fb3335ull,
    0xbc7160139cd8dc5dull, 0x3fefec9a3e778061ull, 0xbc905e7a108766d1ull, 0x3fefe315e86e7f85ull,
    0x3c8cd2523567f613ull, 0x3fefd9b0d3158574ull, 0xbc8bce8023f98efaull, 0x3fefd06b29ddf6deull,
    0x3c60f74e61e6c861ull, 0x3fefc74518759bc8ull, 0x3c90a3e45b33d399ull, 0x3fefbe3ecac6f383ull,
    0x3c979aa65d837b6dull, 0x3fefb5586cf9890full, 0x3c8eb51a92fdeffcull, 0x3fefac922b7247f7ull,
    0x3c3ebe3d702f9cd1ull, 0x3fefa3ec32d3d1a2ull, 0xbc6a033489906e0bull, 0x3fef9b66affed31bull,
    0xbc9556522a2fbd0eull, 0x3fef9301d0125b51ull, 0xbc5080ef8c4eea55ull, 0x3fef8abdc06c31ccull,
    0xbc91c923b9d5f416ull, 0x3fef829aaea92de0ull, 0x3c80d3e3e95c55afull, 0x3fef7a98c8a58e51ull,
    0xbc801b15eaa59348ull, 0x3fef72b83c7d517bull, 0xbc8f1ff055de323dull, 0x3fef6af9388c8deaull,
    0x3c8b898c3f1353bfull, 0x3fef635beb6fcb75ull, 0xbc96d99c7611eb26ull, 0x3fef5be084045cd4ull,
    0x3c9aecf73e3a2f60ull, 0x3fef54873168b9aaull, 0xbc8fe782cb86389dull, 0x3fef4d5022fcd91dull,
    0x3c8a6f4144a6c38dull, 0x3fef463b88628cd6ull, 0x3c807a05b0e4047dull, 0x3fef3f49917ddc96ull,
    0x3c968efde3a8a894ull, 0x3fef387a6e756238ull, 0x3c875e18f274487dull, 0x3fef31ce4fb2a63full,
    0x3c80472b981fe7f2ull, 0x3fef2b4565e27cddull, 0xbc96b87b3f71085eull, 0x3fef24dfe1f56381ull,
    0x3c82f7e16d09ab31ull, 0x3fef1e9df51fdee1ull, 0xbc3d219b1a6fbffaull, 0x3fef187fd0dad990ull,
    0x3c8b3782720c0ab4ull, 0x3fef1285a6e4030bull, 0x3c6e149289cecb8full, 0x3fef0cafa93e2f56ull,
    0x3c834d754db0abb6ull, 0x3fef06fe0a31b715ull, 0x3c864201e2ac744cull, 0x3fef0170fc4cd831ull,
    0x3c8fdd395dd3f84aull, 0x3feefc08b26416ffull, 0xbc86a3803b8e5b04ull, 0x3feef6c55f929ff1ull,
    0xbc924aedcc4b5068ull, 0x3feef1a7373aa9cbull, 0xbc9907f81b512d8eull, 0x3feeecae6d05d866ull,
    0xbc71d1e83e9436d2ull, 0x3feee7db34e59ff7ull, 0xbc991919b3ce1b15ull, 0x3feee32dc313a8e5ull,
    0x3c859f48a72a4c6dull, 0x3feedea64c123422ull, 0xbc9312607a28698aull, 0x3feeda4504ac801cull,
    0xbc58a78f4817895bull, 0x3feed60a21f72e2aull, 0xbc7c2c9b67499a1bull, 0x3feed1f5d950a897ull,
    0x3c4363ed60c2ac11ull, 0x3feece086061892dull, 0x3c9666093b0664efull, 0x3feeca41ed1d0057ull,
    0x3c6ecce1daa10379ull, 0x3feec6a2b5c13cd0ull, 0x3c93ff8e3f0f1230ull, 0x3feec32af0d7d3deull,
    0x3c7690cebb7aafb0ull, 0x3feebfdad5362a27ull, 0x3c931dbdeb54e077ull, 0x3feebcb299fddd0dull,
    0xbc8f94340071a38eull, 0x3feeb9b2769d2ca7ull, 0xbc87deccdc93a349ull, 0x3feeb6daa2cf6642ull,
    0xbc78dec6bd0f385full, 0x3feeb42b569d4f82ull, 0xbc861246ec7b5cf6ull, 0x3feeb1a4ca5d920full,
    0x3c93350518fdd78eull, 0x3feeaf4736b527daull, 0x3c7b98b72f8a9b05ull, 0x3feead12d497c7fdull,
    0x3c9063e1e21c5409ull, 0x3feeab07dd485429ull, 0x3c34c7855019c6eaull, 0x3feea9268a5946b7ull,
    0x3c9432e62b64c035ull, 0x3feea76f15ad2148ull, 0xbc8ce44a6199769full, 0x3feea5e1b976dc09ull,
    0xbc8c33c53bef4da8ull, 0x3feea47eb03a5585ull, 0xbc845378892be9aeull, 0x3feea34634ccc320ull,
    0xbc93cedd78565858ull, 0x3feea23882552225ull, 0x3c5710aa807e1964ull, 0x3feea155d44ca973ull,
    0xbc93b3efbf5e2228ull, 0x3feea09e667f3bcdull, 0xbc6a12ad8734b982ull, 0x3feea012750bdabfull,
    0xbc6367efb86da9eeull, 0x3fee9fb23c651a2full, 0xbc80dc3d54e08851ull, 0x3fee9f7df9519484ull,
    0xbc781f647e5a3ecfull, 0x3fee9f75e8ec5f74ull, 0xbc86ee4ac08b7db0ull, 0x3fee9f9a48a58174ull,
    0xbc8619321e55e68aull, 0x3fee9feb564267c9ull, 0x3c909ccb5e09d4d3ull, 0x3feea0694fde5d3full,
    0xbc7b32dcb94da51dull, 0x3feea11473eb0187ull, 0x3c94ecfd5467c06bull, 0x3feea1ed0130c132ull,
    0x3c65ebe1abd66c55ull, 0x3feea2f336cf4e62ull, 0xbc88a1c52fb3cf42ull, 0x3feea427543e1a12ull,
    0xbc9369b6f13b3734ull, 0x3feea589994cce13ull, 0xbc805e843a19ff1eull, 0x3feea71a4623c7adull,
    0xbc94d450d872576eull, 0x3feea8d99b4492edull, 0x3c90ad675b0e8a00ull, 0x3feeaac7d98a6699ull,
    0x3c8db72fc1f0eab4ull, 0x3feeace5422aa0dbull, 0xbc65b6609cc5e7ffull, 0x3feeaf3216b5448cull,
    0x3c7bf68359f35f44ull, 0x3feeb1ae99157736ull, 0xbc93091fa71e3d83ull, 0x3feeb45b0b91ffc6ull,
    0xbc5da9b88b6c1e29ull, 0x3feeb737b0cdc5e5ull, 0xbc6c23f97c90b959ull, 0x3feeba44cbc8520full,
    0xbc92434322f4f9aaull, 0x3feebd829fde4e50ull, 0xbc85ca6cd7668e4bull, 0x3feec0f170ca07baull,
    0x3c71affc2b91ce27ull, 0x3feec49182a3f090ull, 0x3c6dd235e10a73bbull, 0x3feec86319e32323ull,
    0xbc87c50422622263ull, 0x3feecc667b5de565ull, 0x3c8b1c86e3e231d5ull, 0x3feed09bec4a2d33ull,
    0xbc91bbd1d3bcbb15ull, 0x3feed503b23e255dull, 0x3c90cc319cee31d2ull, 0x3feed99e1330b358ull,
    0x3c8469846e735ab3ull, 0x3feede6b5579fdbfull, 0xbc82dfcd978e9db4ull, 0x3feee36bbfd3f37aull,
    0x3c8c1a7792cb3387ull, 0x3feee89f995ad3adull, 0xbc907b8f4ad1d9faull, 0x3feeee07298db666ull,
    0xbc55c3d956dcaebaull, 0x3feef3a2b84f15fbull, 0xbc90a40e3da6f640ull, 0x3feef9728de5593aull,
    0xbc68d6f438ad9334ull, 0x3feeff76f2fb5e47ull, 0xbc91eee26b588a35ull, 0x3fef05b030a1064aull,
    0x3c74ffd70a5fddcdull, 0x3fef0c1e904bc1d2ull, 0xbc91bdfbfa9298acull, 0x3fef12c25bd71e09ull,
    0x3c736eae30af0cb3ull, 0x3fef199bdd85529cull, 0x3c8ee3325c9ffd94ull, 0x3fef20ab5fffd07aull,
    0x3c84e08fd10959acull, 0x3fef27f12e57d14bull, 0x3c63cdaf384e1a67ull, 0x3fef2f6d9406e7b5ull,
    0x3c676b2c6c921968ull, 0x3fef3720dcef9069ull, 0xbc808a1883ccb5d2ull, 0x3fef3f0b555dc3faull,
    0xbc8fad5d3ffffa6full, 0x3fef472d4a07897cull, 0xbc900dae3875a949ull, 0x3fef4f87080d89f2ull,
    0x3c74a385a63d07a7ull, 0x3fef5818dcfba487ull, 0xbc82919e2040220full, 0x3fef60e316c98398ull,
    0x3c8e5a50d5c192acull, 0x3fef69e603db3285ull, 0x3c843a59ac016b4bull, 0x3fef7321f301b460ull,
    0xbc82d52107b43e1full, 0x3fef7c97337b9b5full, 0xbc892ab93b470dc9ull, 0x3fef864614f5a129ull,
    0x3c74b604603a88d3ull, 0x3fef902ee78b3ff6ull, 0x3c83c5ec519d7271ull, 0x3fef9a51fbc74c83ull,
    0xbc8ff7128fd391f0ull, 0x3fefa4afa2a490daull, 0xbc8dae98e223747dull, 0x3fefaf482d8e67f1ull,
    0x3c8ec3bc41aa2008ull, 0x3fefba1bee615a27ull, 0x3c842b94c3a9eb32ull, 0x3fefc52b376bba97ull,
    0x3c8a64a931d185eeull, 0x3fefd0765b6e4540ull, 0xbc8e37bae43be3edull, 0x3fefdbfdad9cbe14ull,
    0x3c77893b4d91cd9dull, 0x3fefe7c1819e90d8ull, 0x3c5305c14160cc89ull, 0x3feff3c22b8f71f1ull,
};

static uint64_t crm_asuint64(double f) {
  b64u64_u t;
  t.f = f;
  return t.u;
}

static double crm_asdouble(uint64_t i) {
  b64u64_u t;
  t.u = i;
  return t.f;
}

/* Top 12 bits of a double (sign and exponent bits). */
static uint32_t top12(double x) { return (uint32_t)(crm_asuint64(x) >> 52); }

/* Compute y+TAIL = log(x) where the rounded result is y and TAIL has about
   additional 15 bits precision. IX is the bit representation of x, but
   normalized in the subnormal range using the sign bit for the exponent. */
static double log_inline(uint64_t ix, double *tail) {
  double z, r, y, invc, logc, logctail, kd, hi, t1, t2, lo, lo1, lo2, p;
  double ar, ar2, ar3, lo3, lo4;
  uint64_t iz, tmp;
  int k, i;

  /* x = 2^k z; where z is in range [OFF,2*OFF) and exact.
     The range is split into N subintervals.
     The ith subinterval contains z and c is near its center. */
  tmp = ix - POW_OFF;
  i = (int)((tmp >> (52 - POW_LOG_TABLE_BITS)) % POW_N);
  k = (int)((int64_t)tmp >> 52); /* arithmetic shift */
  iz = ix - (tmp & 0xfffull << 52);
  z = crm_asdouble(iz);
  kd = (double)k;

  /* log(x) = k*Ln2 + log(c) + log1p(z/c-1). */
  invc = pow_tab[i].invc;
  logc = pow_tab[i].logc;
  logctail = pow_tab[i].logctail;

  /* Note: 1/c is j/N or j/N/2 where j is an integer in [N,2N) and
     |z/c - 1| < 1/N, so r = z/c - 1 is exactly representible. */
  r = CRM_FMA(z, invc, -1.0);

  /* k*Ln2 + log(c) + r. */
  t1 = CRM_FMA(kd, pow_ln2hi, logc);
  t2 = t1 + r;
  lo1 = CRM_FMA(kd, pow_ln2lo, logctail);
  lo2 = t1 - t2 + r;

  ar = pow_poly[0] * r; /* A[0] = -0.5. */
  ar2 = r * ar;
  ar3 = r * ar2;
  /* k*Ln2 + log(c) + r + A[0]*r*r. */
  hi = t2 + ar2;
  lo3 = CRM_FMA(ar, r, -ar2);
  lo4 = t2 - hi + ar2;
  /* p = log1p(r) - r - A[0]*r*r. */
  p = CRM_FMA(ar2, CRM_FMA(ar2, CRM_FMA(r, pow_poly[6], pow_poly[5]), CRM_FMA(r, pow_poly[4], pow_poly[3])),
              CRM_FMA(r, pow_poly[2], pow_poly[1]));
  lo = CRM_FMA(ar3, p, lo1 + lo2 + lo3 + lo4);
  y = hi + lo;
  *tail = hi - y + lo;
  return y;
}

/* Handle cases that may overflow or underflow when computing the result that
   is scale*(1+TMP) without intermediate rounding. */
static double pow_specialcase(double tmp, uint64_t sbits, uint64_t ki) {
  double scale, y;

  if ((ki & 0x80000000) == 0) {
    /* k > 0, the exponent of scale might have overflowed by <= 460. */
    sbits -= 1009ull << 52;
    scale = crm_asdouble(sbits);
    y = 0x1p1009 * CRM_FMA(tmp, scale, scale);
    return y;
  }
  /* k < 0, need special care in the subnormal range. */
  sbits += 1022ull << 52;
  /* Note: sbits is signed scale. */
  scale = crm_asdouble(sbits);
  y = scale + scale * tmp;
  if (fabs(y) < 1.0) {
    /* Round y to the right precision before scaling it into the subnormal
       range to avoid double rounding. */
    double hi, lo, one = 1.0;
    if (y < 0.0) one = -1.0;
    lo = scale - y + scale * tmp;
    hi = one + y;
    lo = one - hi + y + lo;
    y = (hi + lo) - one;
    /* Fix the sign of 0. */
    if (y == 0.0) y = crm_asdouble(sbits & 0x8000000000000000ull);
  }
  y = 0x1p-1022 * y;
  return y;
}

#define SIGN_BIAS (0x800 << EXP_TABLE_BITS)

/* Computes sign*exp(x+xtail) where |xtail| < 2^-8/N and |xtail| <= |x|.
   The sign_bias argument is SIGN_BIAS or 0 and sets the sign to -1 or 1. */
static double exp_inline(double x, double xtail, uint32_t sign_bias) {
  uint32_t abstop;
  uint64_t ki, idx, top, sbits;
  double kd, r, r2, scale, tail, tmp;

  abstop = top12(x) & 0x7ff;
  if (__builtin_expect(abstop - top12(0x1p-54) >= top12(512.0) - top12(0x1p-54), 0)) {
    if (abstop - top12(0x1p-54) >= 0x80000000) {
      /* Avoid spurious underflow for tiny x. */
      /* Note: 0 is common input. */
      double one = 1.0 + x;
      return sign_bias ? -one : one;
    }
    if (abstop >= top12(1024.0)) {
      /* Note: inf and nan are already handled. */
      if (crm_asuint64(x) >> 63)
        return sign_bias ? -0.0 : 0.0; /* underflow */
      else
        return sign_bias ? -HUGE_VAL : HUGE_VAL; /* overflow */
    }
    /* Large x is special cased below. */
    abstop = 0;
  }

  /* exp(x) = 2^(k/N) * exp(r), with exp(r) in [2^(-1/2N),2^(1/2N)]. */
  /* x = ln2/N*k + r, with int k and r in [-ln2/2N, ln2/2N]. */
  kd = CRM_FMA(x, exp_invln2N, exp_shift);
  ki = crm_asuint64(kd);
  kd -= exp_shift;
  r = CRM_FMA(kd, exp_negln2loN, CRM_FMA(kd, exp_negln2hiN, x));
  /* The code assumes 2^-200 < |xtail| < 2^-8/N. */
  r += xtail;
  /* 2^(k/N) ~= scale * (1 + tail). */
  idx = 2 * (ki % EXP_N);
  top = (ki + sign_bias) << (52 - EXP_TABLE_BITS);
  tail = crm_asdouble(exp_tab[idx]);
  /* This is only a valid scale when -1023*N < k < 1024*N. */
  sbits = exp_tab[idx + 1] + top;
  /* exp(x) = 2^(k/N) * exp(r) ~= scale + scale * (tail + exp(r) - 1). */
  r2 = r * r;
  tmp = CRM_FMA(r2 * r2, CRM_FMA(r, exp_poly[3], exp_poly[2]),
                CRM_FMA(r2, CRM_FMA(r, exp_poly[1], exp_poly[0]), tail + r));
  if (__builtin_expect(abstop == 0, 0)) return pow_specialcase(tmp, sbits, ki);
  scale = crm_asdouble(sbits);
  /* Note: tmp == 0 or |tmp| > 2^-200 and scale > 2^-739, so there
     is no spurious underflow here even without fma. */
  return CRM_FMA(tmp, scale, scale);
}

/* Returns 0 if not int, 1 if odd int, 2 if even int. The argument is
   the bit representation of a non-zero finite floating-point value. */
static int checkint(uint64_t iy) {
  int e = (int)(iy >> 52 & 0x7ff);
  if (e < 0x3ff) return 0;
  if (e > 0x3ff + 52) return 2;
  if (iy & ((1ull << (0x3ff + 52 - e)) - 1)) return 0;
  if (iy & (1ull << (0x3ff + 52 - e))) return 1;
  return 2;
}

/* Whether x is a signaling NaN (glibc's issignaling_inline: pow(sNaN, 0) is NaN there, as pow(1, sNaN)) */
static int issignaling_inline(double x) {
  uint64_t ix = crm_asuint64(x);
  return 2 * (ix ^ 0x0008000000000000ull) > 2 * 0x7ff8000000000000ull;
}

/* Returns 1 if input is the bit representation of 0, infinity or nan. */
static int zeroinfnan(uint64_t i) { return 2 * i - 1 >= 2 * crm_asuint64(INFINITY) - 1; }

double mrbbc_crm_pow(double x, double y) {
  uint32_t sign_bias = 0;
  uint64_t ix, iy;
  uint32_t topx, topy;
  double lo, hi, ehi, elo;

  ix = crm_asuint64(x);
  iy = crm_asuint64(y);
  topx = top12(x);
  topy = top12(y);
  if (__builtin_expect(topx - 0x001 >= 0x7ff - 0x001 || (topy & 0x7ff) - 0x3be >= 0x43e - 0x3be, 0)) {
    /* Note: if |y| > 1075 * ln2 * 2^53 ~= 0x1.749p62 then pow(x,y) = inf/0
       and if |y| < 2^-54 / 1075 ~= 0x1.e7b6p-65 then pow(x,y) = +-1. */
    /* Special cases: (x < 0x1p-126 or inf or nan) or
       (|y| < 0x1p-65 or |y| >= 0x1p63 or nan). */
    if (__builtin_expect(zeroinfnan(iy), 0)) {
      if (2 * iy == 0) return issignaling_inline(x) ? x + y : 1.0;
      if (ix == crm_asuint64(1.0)) return issignaling_inline(y) ? x + y : 1.0;
      if (2 * ix > 2 * crm_asuint64(INFINITY) || 2 * iy > 2 * crm_asuint64(INFINITY)) return x + y;
      if (2 * ix == 2 * crm_asuint64(1.0)) return 1.0;
      if ((2 * ix < 2 * crm_asuint64(1.0)) == !(iy >> 63)) return 0.0; /* |x|<1 && y==inf or |x|>1 && y==-inf. */
      return y * y;
    }
    if (__builtin_expect(zeroinfnan(ix), 0)) {
      double x2 = x * x;
      if (ix >> 63 && checkint(iy) == 1) x2 = -x2;
      return iy >> 63 ? 1 / x2 : x2;
    }
    /* Here x and y are non-zero finite. */
    if (ix >> 63) {
      /* Finite x < 0. */
      int yint = checkint(iy);
      if (yint == 0) return (x - x) / (x - x); /* invalid */
      if (yint == 1) sign_bias = SIGN_BIAS;
      ix &= 0x7fffffffffffffffull;
      topx &= 0x7ff;
    }
    if ((topy & 0x7ff) - 0x3be >= 0x43e - 0x3be) {
      /* Note: sign_bias == 0 here because y is not odd. */
      if (ix == crm_asuint64(1.0)) return 1.0;
      if ((topy & 0x7ff) < 0x3be) {
        /* |y| < 2^-65, x^y ~= 1 + y*log(x). */
        return ix > crm_asuint64(1.0) ? 1.0 + y : 1.0 - y;
      }
      return (ix > crm_asuint64(1.0)) == (topy < 0x800) ? HUGE_VAL : 0.0;
    }
    if (topx == 0) {
      /* Normalize subnormal x so exponent becomes negative. */
      ix = crm_asuint64(x * 0x1p52);
      ix &= 0x7fffffffffffffffull;
      ix -= 52ull << 52;
    }
  }

  hi = log_inline(ix, &lo);
  ehi = y * hi;
  elo = CRM_FMA(y, lo, CRM_FMA(y, hi, -ehi));
  return exp_inline(ehi, elo, sign_bias);
}

#undef CRM_FMA
#undef PI_H
#undef PI_L
#undef PI_OVER2_H
#undef PI_OVER2_L
#undef POW_LOG_TABLE_BITS
#undef POW_N
#undef POW_OFF
#undef EXP_TABLE_BITS
#undef EXP_N
#undef SIGN_BIAS
#undef CRM_ZEROINFNAN
