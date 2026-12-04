/* The test of mrbrt_crmath.c (the sin, cos, atan2, hypot, pow and fma that the runtime uses on a target that is not
 * hosted, such as the Wio Terminal's newlib), run by tests/mrbbc/runtime/run.sh. C99.
 *
 *   crmath_test           compares them with the host's libm (glibc on the CI) over special values and a million random
 *                         doubles of each kind, and checks the slow paths alone against the fast ones; exit status 1 on
 *                         a failure
 *   crmath_test hash N    prints a hash of their results over N random arguments: run.sh compares the host's with the
 *                         Wio's (built with -DCRMATH_TEST_HASH_ONLY and run on qemu-system-arm), so the code gives the
 *                         same bits on a 32-bit Cortex-M4F with soft double precision
 *
 * sin, cos, atan2 and hypot are correctly rounded; glibc's are not always (about 0.1% of the inputs for sin, cos and
 * atan2, 0.6% for hypot, on glibc 2.39). Where the two differ the difference must be one ulp, and where long double has
 * more precision than double (x86-64), its sinl, cosl, atan2l and hypotl must show that the result here is the nearer
 * one (or be too close to the midpoint to tell). pow is glibc's own code: on x86-64 glibc with FMA (the host of the
 * suite's expected outputs) it must give glibc's bits; elsewhere it may differ by one ulp. fma must be exact. */
#include "mrbrt_crmath.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) {
  rng ^= rng << 13;
  rng ^= rng >> 7;
  rng ^= rng << 17;
  return rng;
}
static double u01(void) { return (double)(rnd() >> 11) * 0x1p-53; }
static double rbits(void) {
  b64u64_u t;
  t.u = rnd();
  return t.f;
}
/* +-(1 + u) * 2^e with e uniform in [lo, hi] (each call draws in a fixed order, so the host and the Wio agree) */
static double rexp(int lo, int hi) {
  double m = 1 + u01();
  int e = lo + (int)(rnd() % (uint64_t)(hi - lo + 1));
  double s = (rnd() & 1) ? -1.0 : 1.0;
  return ldexp(m, e) * s;
}
/* an argument of kind i % 4: any bit pattern (NaN, infinities, subnormals), uniform in [-10, 10], or an exponent uniform in
   [-30, 30] or over the whole range (subnormals too) */
static double arg(long i) {
  switch (i & 3) {
  case 0: return rbits();
  case 1: return (u01() * 2 - 1) * 10;
  case 2: return rexp(-30, 30);
  default: return rexp(-1074, 1023);
  }
}

static unsigned long long hash = 1469598103934665603ull;
static void mix(double d) {
  b64u64_u t;
  t.f = d;
  if (d != d) t.u = 1; /* any NaN */
  hash = (hash ^ t.u) * 1099511628211ull;
}

static int hash_run(long n) {
  long i;
  for (i = 0; i < n; i++) {
    double x = arg(i), y = arg(i), z = rbits(), w = (u01() * 2 - 1) * 1000;
    mix(mrbbc_crm_sin(x));
    mix(mrbbc_crm_cos(x));
    mix(mrbbc_crm_atan2(x, y));
    mix(mrbbc_crm_hypot(x, y));
    mix(mrbbc_crm_fma(x, y, z));
    mix(mrbbc_crm_fma(x, y, -x * y));
    mix(mrbbc_crm_pow(fabs(x), y));
    mix(mrbbc_crm_pow(fabs(x), w));
    mix(mrbbc_crm_pow(x, w > 0 ? 3.0 : -3.0));
    if (isfinite(x) && fabs(x) > 0x1p-25 && (i % 4) == 1) {
      mix(sin_accurate(x));
      mix(cos_accurate(fabs(x)));
    }
    if (isfinite(x) && isfinite(y) && x != 0 && y != 0 && (i % 64) == 1) mix(atan2_accurate(x, y));
  }
  printf("crmath hash %ld %016llx\n", n, hash);
  return 0;
}

#ifdef CRMATH_TEST_HASH_ONLY
int main(void) { return hash_run(4000); }
#else
#include <float.h>

/* libm through pointers: GCC would otherwise fold calls with constant arguments, and turn sin(x) and cos(x) into one
   sincos(x), which glibc computes differently for a huge x */
static double (*volatile libm_sin)(double) = sin, (*volatile libm_cos)(double) = cos;
static double (*volatile libm_atan2)(double, double) = atan2, (*volatile libm_hypot)(double, double) = hypot;
static double (*volatile libm_pow)(double, double) = pow;
static double (*volatile libm_fma)(double, double, double) = fma;
static long double (*volatile libm_sinl)(long double) = sinl, (*volatile libm_cosl)(long double) = cosl;
static long double (*volatile libm_atan2l)(long double, long double) = atan2l;
static long double (*volatile libm_hypotl)(long double, long double) = hypotl;

static long failures;
static int same(double a, double b) {
  b64u64_u x, y;
  x.f = a;
  y.f = b;
  return x.u == y.u || (a != a && b != b);
}

/* the ulps between two finite doubles of the same sign, or -1 */
static long long ulps(double a, double b) {
  b64u64_u x, y;
  x.f = a;
  y.f = b;
  if (!isfinite(a) || !isfinite(b) || (x.u >> 63) != (y.u >> 63)) return -1;
  return x.u > y.u ? (long long)(x.u - y.u) : (long long)(y.u - x.u);
}

static void fail(const char *fn, double x, double y, double got, double want, const char *why) {
  if (failures++ < 20) printf("FAIL %s(%a, %a): %a, libm %a: %s\n", fn, x, y, got, want, why);
}

/* the counts of a correctly rounded function: the arguments, where libm differs, and of those where long double shows
   that libm's is the farther from the exact value, or is too close to the midpoint to tell */
typedef struct { const char *name; int trig; long n, differ, confirmed, undecided; } Stat;

/* got (correctly rounded) against libm's want: equal, or one ulp apart with got the nearer to ref (long double), when
   long double can tell. glibc's sin and cos are off by up to 9 ulps on the hardest huge arguments (x near a multiple of
   pi/2, a tiny result): there got must be the nearer. */
static void check_cr(Stat *s, double x, double y, double got, double want, long double ref) {
  long long d;
  s->n++;
  if (same(got, want)) return;
  s->differ++;
  d = ulps(got, want);
  if (d != 1 && !(s->trig && d > 1 && d <= 16 && fabs(x) >= 0x1p27)) {
    fail(s->name, x, y, got, want, "not one ulp apart");
    return;
  }
#if LDBL_MANT_DIG >= 64
  {
    /* long double has 11 more bits: a reference within 2^-9 ulp of the midpoint does not tell */
    long double mid = ((long double)got + (long double)want) / 2, ulp = fabsl((long double)got - (long double)want);
    if (d == 1 && fabsl(ref - mid) <= ulp * 0x1p-9L) {
      s->undecided++;
      return;
    }
    if (!(fabsl(ref - (long double)got) < fabsl(ref - (long double)want))) {
      fail(s->name, x, y, got, want, "libm's is nearer");
      return;
    }
    s->confirmed++;
  }
#else
  (void)ref;
#endif
}

static void report(const Stat *s) {
  printf("crmath: %s: %ld arguments, %ld differ from libm (long double shows libm's off in %ld, too close to tell %ld)\n",
         s->name, s->n, s->differ, s->confirmed, s->undecided);
}

int main(int argc, char **argv) {
  static const double special[] = {
      0.0, -0.0, 0x1p-1074, -0x1p-1074, 0x0.fffffffffffffp-1022, 0x1p-1022, -0x1p-1022, 0x1p-1000, 0x1p-600,
      0x1.6a09e667f3bccp-27, 0x1.6a09e667f3bcdp-27, 0x1.7137449123ef6p-26, 0x1p-25, 0x1.d12ed0af1a27fp-27,
      0x1.e0000000001c2p-20, 0x1.8000000000009p-23, 0x1.800000000024p-20, 0x1p-11, 0.5, -0.5, 1.0, -1.0, 2.0, 3.0,
      0x1.921fb54442d18p+0, 0x1.921fb54442d18p+1, -0x1.921fb54442d18p+1, 0x1.921fb54442d17p+2, 0x1.921fb54442d18p+2,
      10.0, 100.0, 1e6, 0x1p52, 0x1p53, 0x1.6ac5b262ca1ffp+849, 0x1.6ac5b262ca1ffp+851, 0x1.61a3db8c8d129p+1023,
      0x1p1023, DBL_MAX, -DBL_MAX, 1e300, -1e300, 1.0 / 0.0, -1.0 / 0.0, 0.0 / 0.0};
  const int nspecial = (int)(sizeof special / sizeof special[0]);
  long n = 1000000, i;
  int a, b, fma_host = 0;
  Stat ssin = {"sin", 1, 0, 0, 0, 0}, scos = {"cos", 1, 0, 0, 0, 0}, satan2 = {"atan2", 0, 0, 0, 0, 0},
       shypot = {"hypot", 0, 0, 0, 0, 0};
  long pow_n = 0, pow_differ = 0, fma_n = 0, slow_n = 0;

  if (argc == 3 && strcmp(argv[1], "hash") == 0) return hash_run(atol(argv[2]));
  if (argc != 1) {
    fprintf(stderr, "usage: %s [hash N]\n", argv[0]);
    return 2;
  }
#if defined(__GLIBC__) && defined(__x86_64__) && defined(__GNUC__)
  /* glibc's pow on x86-64 is its FMA build where the processor has FMA */
  fma_host = __builtin_cpu_supports("fma");
#endif

  /* the special values and their negations, and every pair of them */
  for (a = 0; a < 2 * nspecial; a++) {
    double x = a < nspecial ? special[a] : -special[a - nspecial];
    check_cr(&ssin, x, 0, mrbbc_crm_sin(x), libm_sin(x), libm_sinl(x));
    check_cr(&scos, x, 0, mrbbc_crm_cos(x), libm_cos(x), libm_cosl(x));
    for (b = 0; b < 2 * nspecial; b++) {
      double y = b < nspecial ? special[b] : -special[b - nspecial], p = mrbbc_crm_pow(x, y), q = libm_pow(x, y);
      check_cr(&satan2, x, y, mrbbc_crm_atan2(x, y), libm_atan2(x, y), libm_atan2l(x, y));
      check_cr(&shypot, x, y, mrbbc_crm_hypot(x, y), libm_hypot(x, y), libm_hypotl(x, y));
      if (!same(p, q) && (fma_host || ulps(p, q) != 1)) fail("pow", x, y, p, q, "differs from glibc");
      if (!same(mrbbc_crm_fma(x, y, 1.0), libm_fma(x, y, 1.0)))
        fail("fma", x, y, mrbbc_crm_fma(x, y, 1.0), libm_fma(x, y, 1.0), "not exact");
      if (!same(mrbbc_crm_fma(x, y, -x * y), libm_fma(x, y, -x * y)))
        fail("fma", x, y, mrbbc_crm_fma(x, y, -x * y), libm_fma(x, y, -x * y), "not exact");
    }
  }

  /* n random arguments of each kind (arg()) */
  for (i = 0; i < n; i++) {
    double x = arg(i), y = arg(i), z = rbits(), w = (u01() * 2 - 1) * 1000, s, c;
    check_cr(&ssin, x, 0, mrbbc_crm_sin(x), libm_sin(x), libm_sinl(x));
    check_cr(&scos, x, 0, mrbbc_crm_cos(x), libm_cos(x), libm_cosl(x));
    mrbbc_crm_sincos(x, &s, &c);
    if (!same(s, mrbbc_crm_sin(x)) || !same(c, mrbbc_crm_cos(x))) fail("sincos", x, 0, s, c, "differs from sin and cos");
    check_cr(&satan2, x, y, mrbbc_crm_atan2(x, y), libm_atan2(x, y), libm_atan2l(x, y));
    check_cr(&shypot, x, y, mrbbc_crm_hypot(x, y), libm_hypot(x, y), libm_hypotl(x, y));
    {
      /* pow of a positive x, a y of either sign, an integer y, and a negative x with an integer y */
      double px[3], py[3];
      int k;
      px[0] = fabs(x);
      py[0] = (i & 1) ? y : w;
      px[1] = fabs(x);
      py[1] = floor(w / 10);
      px[2] = -u01() * 4;
      py[2] = floor(w / 50);
      for (k = 0; k < 3; k++) {
        double p = mrbbc_crm_pow(px[k], py[k]), q = libm_pow(px[k], py[k]);
        pow_n++;
        if (same(p, q)) continue;
        pow_differ++;
        if (fma_host || ulps(p, q) != 1) fail("pow", px[k], py[k], p, q, "differs from glibc");
      }
    }
    fma_n += 2;
    if (!same(mrbbc_crm_fma(x, y, z), libm_fma(x, y, z)))
      fail("fma", x, y, mrbbc_crm_fma(x, y, z), libm_fma(x, y, z), "not exact");
    if (!same(mrbbc_crm_fma(x, y, -x * y), libm_fma(x, y, -x * y)))
      fail("fma", x, y, mrbbc_crm_fma(x, y, -x * y), libm_fma(x, y, -x * y), "not exact (x*y - round(x*y))");

    /* The slow paths alone (the fast ones round correctly when their test passes, so the two agree): they run on few
       inputs otherwise, and hold the 128-bit arithmetic that the Wio does in 32-bit words. */
    if (isfinite(x) && fabs(x) > 0x1p-25 && (i % 8) == 1) {
      slow_n++;
      if (!same(sin_accurate(x), mrbbc_crm_sin(x))) fail("sin_accurate", x, 0, sin_accurate(x), mrbbc_crm_sin(x), "differs");
      if (!same(cos_accurate(fabs(x)), mrbbc_crm_cos(x)))
        fail("cos_accurate", x, 0, cos_accurate(fabs(x)), mrbbc_crm_cos(x), "differs");
    }
    if (isfinite(x) && isfinite(y) && x != 0 && y != 0 && (i % 64) == 1) {
      slow_n++;
      if (!same(atan2_accurate(x, y), mrbbc_crm_atan2(x, y)))
        fail("atan2_accurate", x, y, atan2_accurate(x, y), mrbbc_crm_atan2(x, y), "differs");
    }
    if (isfinite(x) && isfinite(y) && x != 0 && y != 0 && (i % 4) == 1) {
      /* as_hypot_hard takes the scaled pair of mrbbc_crm_hypot: the larger in [1, 2), at most 2^26 times the smaller */
      double u = fabs(x) > fabs(y) ? fabs(x) : fabs(y), v = fabs(x) > fabs(y) ? fabs(y) : fabs(x);
      if (u / v < 0x1p26) {
        int e;
        double uu = frexp(u, &e) * 2, vv = ldexp(v, 1 - e);
        slow_n++;
        if (!same(as_hypot_hard(uu, vv), mrbbc_crm_hypot(uu, vv)))
          fail("as_hypot_hard", uu, vv, as_hypot_hard(uu, vv), mrbbc_crm_hypot(uu, vv), "differs");
      }
    }
  }

  report(&ssin);
  report(&scos);
  report(&satan2);
  report(&shypot);
  printf("crmath: pow: %ld arguments, %ld differ from libm by one ulp (%s)\n", pow_n, pow_differ,
         fma_host ? "none may: glibc's FMA build" : "allowed: not glibc's FMA build");
  printf("crmath: fma: %ld exact; slow paths: %ld checked against the fast ones\n", fma_n, slow_n);
  if (failures) {
    printf("crmath: FAILED (%ld)\n", failures);
    return 1;
  }
  return 0;
}
#endif
