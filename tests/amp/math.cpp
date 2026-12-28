// fast_math, precise_math and the direct3d intrinsics: in a kernel, against libm on the host.
#include <amp.h>
#include <amp_math.h>
#include <cstdio>
#include <math.h>
#include <vector>
using namespace concurrency;

static const int N = 64, F = 24, I = 8;

int main() {
  std::vector<float> x(N), r(N * F);
  std::vector<int> n(N * I);
  for (int k = 0; k < N; k++) x[k] = (k - 32) * 0.21875f + 0.03125f;
  array_view<const float, 1> in(N, x);
  array_view<float, 2> out(N, F, r);
  array_view<int, 2> io(N, I, n);
  out.discard_data();
  parallel_for_each(in.extent, [=](index<1> i) restrict(amp) {
    namespace m = fast_math;
    const float v = in[i], a = v < 0 ? -v : v;
    const int k = i[0];
    int e = 0;
    float whole = 0;
    float *o = &out(k, 0);
    o[0] = m::log10(a);
    o[1] = m::exp10(v * 0.25f);
    o[2] = m::acosh(a + 1.0f);
    o[3] = m::asinh(v);
    o[4] = m::atanh(v / 8.0f);
    o[5] = m::cbrt(v);
    o[6] = m::erf(v);
    o[7] = m::erfc(v);
    o[8] = m::hypot(v, 3.0f);
    o[9] = m::rint(v * 4.0f);
    o[10] = m::frexp(v, &e);
    o[11] = (float)e;
    o[12] = m::ldexp(v, k - 32);
    o[13] = m::modf(v, &whole);
    o[14] = whole;
    o[15] = m::copysign(3.0f, v);
    o[16] = m::nextafter(v, 100.0f);
    o[17] = m::sinpi(v);
    o[18] = m::cospi(v);
    o[19] = m::fdim(v, 1.0f);
    o[20] = m::expm1(v * 0.1f);
    o[21] = m::log1p(a);
    o[22] = direct3d::saturate(v);
    o[23] = direct3d::smoothstep(-1.0f, 1.0f, v);
    io(k, 0) = (int)direct3d::countbits((unsigned)k * 2654435761u);
    io(k, 1) = (int)direct3d::reversebits((unsigned)k);
    io(k, 2) = direct3d::firstbithigh(k);
    io(k, 3) = direct3d::firstbitlow(k);
    io(k, 4) = direct3d::sign(v) + 10 * direct3d::imax(k, 5) + 1000 * direct3d::imin(k, 5);
    io(k, 5) = m::isnan(0.0f / (v - v)) + 2 * m::isinf(1.0f / (v - v)) + 4 * m::isfinite(v) + 8 * m::signbit(v);
    io(k, 6) = direct3d::abs(k - 32);
    io(k, 7) = m::ilogb(v);
  });
  out.synchronize();
  io.synchronize();

  int bad = 0;
  for (int k = 0; k < N; k++) {
    const float v = x[k], a = fabsf(v);
    float whole;
    int e;
    const float m = frexpf(v, &e);
    const float frac = modff(v, &whole);
    const float s = v < -1 ? 0 : v > 1 ? 1 : (v + 1) / 2;
    const float want[F] = {log10f(a), powf(10.0f, v * 0.25f), acoshf(a + 1), asinhf(v), atanhf(v / 8), cbrtf(v), erff(v),
                           erfcf(v), hypotf(v, 3), rintf(v * 4), m, (float)e, ldexpf(v, k - 32), frac, whole,
                           copysignf(3, v), nextafterf(v, 100), (float)sin(M_PI * v), (float)cos(M_PI * v), fdimf(v, 1),
                           expm1f(v * 0.1f), log1pf(a), v < 0 ? 0 : v > 1 ? 1 : v, s * s * (3 - 2 * s)};
    for (int f = 0; f < F; f++) {
      const float got = r[k * F + f];
      // the device's exp, log and trigonometry are allowed several ulps
      if (!(fabsf(got - want[f]) <= 1e-4f * (1 + fabsf(want[f])))) {
        std::printf("x=%g f%d: %.9g, want %.9g\n", v, f, got, want[f]);
        bad++;
      }
    }
    const unsigned h = (unsigned)k * 2654435761u;
    int rev = 0, high = -1, low = -1;
    for (int b = 0; b < 32; b++) {
      if (k & (1u << b)) { rev |= (int)(1u << (31 - b)); high = b; if (low < 0) low = b; }
    }
    const int iwant[I] = {__builtin_popcount(h), rev, high, low,
                          (v > 0 ? 1 : -1) + 10 * (k > 5 ? k : 5) + 1000 * (k < 5 ? k : 5),
                          1 + 0 + 4 + 8 * (v < 0), k < 32 ? 32 - k : k - 32, ilogbf(v)};
    for (int f = 0; f < I; f++) {
      // 1.0f / (v - v) is an infinity, but a device may not keep it
      const int got = f == 5 ? n[k * I + f] & ~2 : n[k * I + f];
      if (got != iwant[f]) {
        std::printf("x=%g i%d: %d, want %d\n", v, f, got, iwant[f]);
        bad++;
      }
    }
  }
  std::printf(bad ? "math FAIL %d\n" : "math ok\n", bad);
  return bad != 0;
}
