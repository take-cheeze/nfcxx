// The rest of <amp_math.h> in a kernel, against libm on the host: gamma, the inverse error functions, remquo, the
// f-suffixed names, direct3d::noise, and the double exp, log, trigonometry and pow to a few ulps.
#include <amp.h>
#include <amp_math.h>
#include <cstdio>
#include <float.h>
#include <math.h>
#include <string.h>
#include <vector>
using namespace concurrency;

static int bad = 0;

static unsigned long long rnd() {
  static unsigned long long s = 0x243f6a8885a308d3ULL;
  s ^= s << 13;
  s ^= s >> 7;
  s ^= s << 17;
  return s;
}
static double uniform(double lo, double hi) { return lo + (hi - lo) * (double)(rnd() >> 11) / 9007199254740992.0; }
static double any_double() {
  for (;;) {
    const unsigned long long u = rnd();
    double d;
    memcpy(&d, &u, 8);
    if (isfinite(d)) return d;
  }
}

// got and want agree: both NaN, the same infinity or zero, or within tol of each other, relative to at least floor
static bool close_f(float got, double want, double tol, double floor) {
  if (isnan(want)) return isnan(got);
  if (isinf((float)want) || isinf(got)) return got == (float)want;
  return fabs(got - want) <= tol * (fabs(want) > floor ? fabs(want) : floor);
}
static void check_f(const char *what, float x, float got, double want, double tol, double floor) {
  if (!close_f(got, want, tol, floor) && bad++ < 40) std::printf("%s(%.9g): %.9g, want %.9g\n", what, x, got, want);
}

static void specials() {
  const float inf = INFINITY, qnan = NAN;
  const float xs[] = {0.0f,   -0.0f,   1.0f,   2.0f,    0.5f,    1.5f,   3.0f,    5.0f,   10.0f,  34.5f,  35.5f, 100.0f,
                      1e30f,  1e-30f,  -1e-30f, -0.25f, -0.5f,   -1.0f,  -2.0f,   -1.5f,  -2.5f,  -3.3f,  -30.5f, -41.5f,
                      -100.5f, -1e30f, inf,    -inf,    qnan,    0.999f, 1.001f,  1.999f, 2.001f, 7.99f,  8.0f,  1e-8f};
  const float ys[] = {0.0f, 1e-40f, 1e-30f, 1e-20f, 1e-8f, 2e-8f, 3e-8f, 1e-4f, 0.1f, 0.5f, 1.0f, 1.5f, 1.999f, 2.0f, -1.0f,
                      3.0f, qnan,   0.999999f, -0.999999f, -0.5f, 0.001f, 1e-3f, -1e-3f, 0.9f};
  const int nx = sizeof xs / sizeof *xs, ny = sizeof ys / sizeof *ys, N = 2048, F = 11;
  std::vector<float> a(N), b(N), r(N * F);
  std::vector<int> n(N * 3);
  for (int k = 0; k < N; k++) {
    a[k] = k < nx ? xs[k] : (float)uniform(k & 1 ? -20 : -1, k & 1 ? 34 : 4);
    b[k] = k < ny ? ys[k] : k & 1 ? (float)uniform(-0.9999999, 1.9999999) : (float)exp(uniform(-80, 0));
  }
  array_view<const float, 1> av(N, a), bv(N, b);
  array_view<float, 2> out(N, F, r);
  array_view<int, 2> io(N, 3, n);
  out.discard_data();
  io.discard_data();
  parallel_for_each(av.extent, [=](index<1> i) restrict(amp) {
    namespace m = precise_math;
    const int k = i[0];
    const float x = av[i], y = bv[i];
    float *o = &out(k, 0);
    o[0] = m::lgamma(x);
    o[1] = fast_math::tgammaf(x);
    o[2] = m::erfinv(y);
    o[3] = fast_math::erfcinvf(y);
    o[4] = m::phif(x);
    o[5] = m::probit(0.5f * y);
    o[6] = m::rcbrtf(x);
    o[7] = direct3d::noise(x);
    o[8] = direct3d::noise(x + 0.001f);
    o[9] = m::scalbnf(x, 3);
    o[10] = m::nanf(k);
    io(k, 0) = m::fpclassify(x);
    io(k, 1) = m::isnormal(x) + 2 * m::signbitf(x);
    io(k, 2) = m::ilogbf(y);
  });
  out.synchronize();
  io.synchronize();
  float lo = 0, hi = 0;
  for (int k = 0; k < N; k++) {
    const float x = a[k], y = b[k], *o = &r[k * F];
    // near the zeros of lgamma below 0 the error is absolute
    check_f("lgamma", x, o[0], lgamma((double)x), 2e-6, x < 0 ? 2 : 1e-3);
    check_f("tgamma", x, o[1], x == 0 ? copysign(INFINITY, x) : tgamma((double)x), 5e-6, FLT_MIN);
    const double p = (double)y, q = 0.5 * y;
    // the inverses, by putting them back into erf and erfc
    // a device may flush a denormal (NVIDIA cannot be asked to keep them)
    if (y > -1 && y < 1) { if (!(y != 0 && fabsf(y) < FLT_MIN && o[2] == 0)) check_f("erf(erfinv)", y, (float)erf((double)o[2]), p, 2e-6, FLT_MIN); }
    else if (y == 1 || y == -1) check_f("erfinv", y, o[2], y * INFINITY, 0, 0);
    else if (!isnan(o[2]) && bad++ < 40) std::printf("erfinv(%g): %g, want nan\n", y, o[2]);
    if (y > 0 && y < 2) {
      // z = erfcinv(y) is right to e when erfc(z) is off by e z erfc'(z); denormal y may have been flushed
      const double z = o[3];
      if (y >= FLT_MIN) check_f("erfc(erfcinv)", y, (float)erfc(z), p, 2e-6 * (1 + 2 * z * z), FLT_MIN);
      if (q >= FLT_MIN) check_f("probit", (float)q, (float)(0.5 * erfc(-o[5] / M_SQRT2)), q, 2e-6 * (1 + o[5] * o[5]), FLT_MIN);
    } else if (y == 0 || y == 2) {
      check_f("erfcinv", y, o[3], y == 0 ? INFINITY : -INFINITY, 0, 0);
    } else if (!isnan(o[3]) && bad++ < 40) {
      std::printf("erfcinv(%g): %g, want nan\n", y, o[3]);
    }
    // phi inherits erfc's approximation
    check_f("phi", x, o[4], 0.5 * erfc(-x / M_SQRT2), 1e-5, 1);
    check_f("rcbrt", x, o[6], 1 / cbrt((double)x), 2e-6, FLT_MIN);
    if (isfinite(x)) {
      if (!(fabsf(o[7]) <= 1.0f) && bad++ < 40) std::printf("noise(%g): %g\n", x, o[7]);
      if (fabsf(x) < 100 && !(fabsf(o[7] - o[8]) < 0.01f) && bad++ < 40) std::printf("noise not smooth at %g\n", x);
      if (x == floorf(x) && o[7] != 0 && bad++ < 40) std::printf("noise(%g): %g, want 0\n", x, o[7]);
      lo = o[7] < lo ? o[7] : lo;
      hi = o[7] > hi ? o[7] : hi;
    }
    check_f("scalbnf", x, o[9], x * 8.0f, 0, 0);
    const int cls = fpclassify(x);
    if ((!isnan(o[10]) || n[k * 3] != cls || n[k * 3 + 1] != (isnormal(x) ? 1 : 0) + 2 * (signbit(x) ? 1 : 0)) && bad++ < 40)
      std::printf("classification of %g: %d %d %g\n", x, n[k * 3], n[k * 3 + 1], o[10]);
  }
  if ((lo > -0.5f || hi < 0.5f) && bad++ < 40) std::printf("noise range [%g, %g]\n", lo, hi);
}

static void remquos() {
  const int N = 1024;
  std::vector<float> a(N), b(N), r(N * 2);
  std::vector<int> n(N);
  const float fixed[][2] = {{5, 3},       {-5, 3},       {5, -3},        {7.5f, 5},     {12.5f, 5},   {1, INFINITY},
                            {INFINITY, 1}, {1, 0},       {0, 1},         {-0.0f, 2},    {1e38f, 3},   {3e38f, 2e38f},
                            {1, 1e-38f},  {NAN, 1},      {2, 2},         {3, 2}};
  const int nf = sizeof fixed / sizeof *fixed;
  for (int k = 0; k < N; k++) {
    a[k] = k < nf ? fixed[k][0] : (float)(uniform(-1, 1) * exp(uniform(-20, 60)));
    b[k] = k < nf ? fixed[k][1] : (float)(uniform(-1, 1) * exp(uniform(-20, 20)));
  }
  array_view<const float, 1> av(N, a), bv(N, b);
  array_view<float, 2> out(N, 2, r);
  array_view<int, 1> quo(N, n);
  out.discard_data();
  quo.discard_data();
  parallel_for_each(av.extent, [=](index<1> i) restrict(amp) {
    int q = 0;
    out(i[0], 0) = precise_math::remquof(av[i], bv[i], &q);
    out(i[0], 1) = fast_math::remainder(av[i], bv[i]);
    quo[i] = q;
  });
  out.synchronize();
  quo.synchronize();
  for (int k = 0; k < N; k++) {
    int q = 0;
    const float want = remquof(a[k], b[k], &q);
    const bool same = isnan(want) ? isnan(r[2 * k]) && isnan(r[2 * k + 1])
                                  : r[2 * k] == want && r[2 * k + 1] == want && signbit(r[2 * k]) == signbit(want) &&
                                        // C asks for the sign and at least 3 bits of the quotient
                                        (abs(n[k]) & 7) == (abs(q) & 7) && ((q & 7) == 0 || (n[k] < 0) == (q < 0));
    // a device may flush a denormal argument
    const bool denormal = (a[k] != 0 && fabsf(a[k]) < FLT_MIN) || (b[k] != 0 && fabsf(b[k]) < FLT_MIN);
    if (!same && !denormal && bad++ < 40) std::printf("remquo(%.9g, %.9g): %.9g %d, want %.9g %d\n", a[k], b[k], r[2 * k], n[k], want, q);
  }
}

// every f-suffixed name, against the unsuffixed one
static void suffixes() {
  std::vector<int> n(1);
  array_view<int, 1> nv(1, n);
  std::vector<float> v(1, 0.375f);
  array_view<const float, 1> in(1, v);
  parallel_for_each(extent<1>(1), [=](index<1>) restrict(amp) {
    namespace m = precise_math;
    const float x = in[0], y = 2.5f;
    int e = 0, e2 = 0;
    float w = 0, w2 = 0, s = 0, c = 0;
    int d = 0;
#define D1(n) d += m::n##f(x) != m::n(x);
#define D2(n) d += m::n##f(x, y) != m::n(x, y);
    D1(log10) D1(exp10) D1(expm1) D1(log1p) D1(erf) D1(erfc) D1(asinh) D1(atanh) D1(cbrt) D1(sinpi) D1(cospi) D1(tanpi)
    D1(rint) D1(nearbyint) D1(logb) D1(lgamma) D1(tgamma) D1(erfinv) D1(erfcinv) D1(phi) D1(probit) D1(rcbrt)
    D2(copysign) D2(fdim) D2(hypot) D2(remainder) D2(nextafter)
    d += m::acoshf(y) != m::acosh(y);
    d += m::fmaf(x, y, x) != m::fma(x, y, x);
    d += m::ilogbf(x) != m::ilogb(x);
    d += m::ldexpf(x, 3) != m::ldexp(x, 3);
    d += m::scalbf(x, 3.0f) != m::scalb(x, 3.0f);
    d += m::frexpf(x, &e) != m::frexp(x, &e2) || e != e2;
    d += m::modff(y, &w) != m::modf(y, &w2) || w != w2;
    m::sincosf(x, &s, &c);
    d += s != m::sinf(x) || c != m::cosf(x);
    d += m::remquof(x, y, &e) != m::remquo(x, y, &e2) || e != e2;
    nv[0] = d;
  });
  nv.synchronize();
  if (n[0]) { std::printf("%d f-suffixed names differ\n", n[0]); bad++; }
}

enum { EXP, EXP2, LOG, LOG2, SIN, COS, TAN, POW, NF };
static const char *const names[NF] = {"exp", "exp2", "log", "log2", "sin", "cos", "tan", "pow"};

static long double reference(int f, double x, double y) {
  switch (f) {
    case EXP: return expl((long double)x);
    case EXP2: return exp2l((long double)x);
    case LOG: return logl((long double)x);
    case LOG2: return log2l((long double)x);
    case SIN: return sinl((long double)x);
    case COS: return cosl((long double)x);
    case TAN: return tanl((long double)x);
    default: return powl((long double)x, (long double)y);
  }
}

// the double functions that were already there, on values the compiler does not know
static void rounding() {
  const double x[] = {0.0, -0.0, 0.3, -0.3, 0.5, -0.5, 0.7, 1.5, 2.5, -2.5, 3.7, -3.7, 4503599627370495.5, 1e300,
                      INFINITY, -INFINITY, NAN, 1.0000000000000002, 1e200};
  const int N = sizeof x / sizeof *x, F = 6;
  std::vector<double> r(N * F);
  array_view<const double, 1> in(N, x);
  array_view<double, 2> out(N, F, r);
  out.discard_data();
  parallel_for_each(in.extent, [=](index<1> i) restrict(amp) {
    namespace m = precise_math;
    const double v = in[i];
    double *o = &out(i[0], 0);
    o[0] = m::rint(v);
    o[1] = m::floor(v);
    o[2] = m::ceil(v);
    o[3] = m::trunc(v);
    o[4] = m::round(v);
    o[5] = m::sqrt(v);
  });
  out.synchronize();
  for (int k = 0; k < N; k++) {
    const double v = x[k], want[F] = {::rint(v), ::floor(v), ::ceil(v), ::trunc(v), ::round(v), ::sqrt(v)};
    for (int f = 0; f < F; f++) {
      const double got = r[k * F + f];
      const bool same = isnan(want[f]) ? isnan(got) : f == 5 ? fabs(got - want[f]) <= 2e-16 * want[f] || got == want[f]
                                                             : got == want[f];
      if (!same && bad++ < 40) std::printf("rounding %d of %.17g: %.17g, want %.17g\n", f, v, got, want[f]);
    }
  }
}

static void doubles() {
  const int N = 40000;
  const double inf = INFINITY, qnan = NAN;
  const double special[][2] = {
      {0.0, 3},      {-0.0, 3},     {0.0, -3},      {-0.0, -3},   {-0.0, -2},   {1, qnan},     {qnan, 0},    {qnan, 1},
      {1, inf},      {-1, inf},     {-1, -inf},     {0.5, inf},   {0.5, -inf},  {2, inf},      {2, -inf},    {inf, 2},
      {inf, -2},     {-inf, 3},     {-inf, -3},     {-inf, 2},    {-2, 3},      {-2, -3},      {-2, 0.5},    {-8, 1.0 / 3},
      {-2, 1e300},   {2, 1e300},    {0.5, 1e300},   {4.9e-324, 2}, {4.9e-324, 0.5}, {1.0000000000000002, 1e18},
      {0.9999999999999999, -1e19},  {2, 1023.5},    {2, -1074},   {2, -1076},   {10, 308},     {10, -320},   {-10, 307},
      {3, 33},       {1e308, 1},    {710, 2},       {709.78271289338397, 1},    {-745.1332191019411, 1},
      {-746, 1},     {1023.9999999, 1},             {-1074, 1},   {-1080, 1},   {1e300, 1},    {-1e300, 1},
      // near multiples of pi/2, and the double that comes closest to one
      {M_PI, 1},     {M_PI_2, 1},   {-M_PI_2, 1},   {355.0, 1},   {1e22, 1},    {-1e22, 1},    {1048576.0, 1},
      {5.3193726483265414e+255, 1}, {DBL_MAX, 1},   {-DBL_MAX, 1}, {DBL_MIN, 1}, {1e-300, 1},  {1e-9, 1},
      {inf, 1},      {-inf, 1},     {qnan, 1}};
  const int ns = sizeof special / sizeof *special;
  for (int f = 0; f < NF; f++) {
    std::vector<double> a(N), b(N, 1.0), r(N);
    for (int k = 0; k < N; k++) {
      double &x = a[k], &y = b[k];
      if (k < ns) { x = special[k][0]; y = special[k][1]; continue; }
      const int c = k % 4;
      switch (f) {
        case EXP: x = c ? uniform(-745, 709.7) : uniform(-1, 1); break;
        case EXP2: x = c ? uniform(-1074, 1023.9) : uniform(-1, 1); break;
        case LOG: case LOG2: x = c == 0 ? uniform(0.5, 2) : c == 1 ? 1 + uniform(-1e-6, 1e-6) : fabs(any_double()); break;
        case SIN: case COS: case TAN:
          x = c == 0 ? uniform(-10, 10) : c == 1 ? uniform(-1e6, 1e6) : c == 2 ? any_double()
                                                 : (double)(int)uniform(-1e7, 1e7) * M_PI_2;
          break;
        default:
          if (c == 0) { x = uniform(0, 10); y = uniform(-10, 10); }
          else if (c == 1) { x = 1 + uniform(-1e-3, 1e-3); y = uniform(-7e5, 7e5); }
          else if (c == 2) { x = fabs(any_double()); y = uniform(-700, 700) / log(x); }  // the whole range of results
          else { x = uniform(-20, 20); y = (double)(int)uniform(-40, 40); }
      }
    }
    array_view<const double, 1> av(N, a), bv(N, b);
    array_view<double, 1> rv(N, r);
    rv.discard_data();
    const int which = f;
    parallel_for_each(rv.extent, [=](index<1> i) restrict(amp) {
      namespace m = precise_math;
      const double x = av[i], y = bv[i];
      rv[i] = which == EXP ? m::exp(x) : which == EXP2 ? m::exp2(x) : which == LOG ? m::log(x)
              : which == LOG2 ? m::log2(x) : which == SIN ? m::sin(x) : which == COS ? m::cos(x)
              : which == TAN ? m::tan(x) : m::pow(x, y);
    });
    rv.synchronize();
    double worst = 0, wx = 0, wy = 0;
    int failures = 0;
    for (int k = 0; k < N; k++) {
      const long double want = reference(f, a[k], b[k]);
      const double w = (double)want, got = r[k];
      double err = 0;
      if (isnan(w)) err = isnan(got) ? 0 : 1e9;
      else if (isinf(w) || w == 0) err = got == w && signbit(got) == signbit(w) ? 0 : 1e9;
      else if (!isfinite(got)) err = 1e9;
      else err = (double)(fabsl(got - want) / (long double)(nextafter(fabs(w), inf) - fabs(w)));
      if (err > worst) { worst = err; wx = a[k]; wy = b[k]; }
      if (!(err <= 3) && failures++ < 3)
        std::printf("%s(%.17g, %.17g): %.17g, want %.17g (%g ulp)\n", names[f], a[k], b[k], got, w, err);
    }
    std::printf("double %-4s within %.2f ulp (at %.17g, %.17g)\n", names[f], worst, wx, wy);
    bad += failures;
  }
}

int main() {
  specials();
  remquos();
  suffixes();
  rounding();
  doubles();
  std::printf(bad ? "math2 FAIL %d\n" : "math2 ok\n", bad);
  return bad != 0;
}
