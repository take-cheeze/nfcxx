// The float math that Vulkan leaves only absolutely accurate (log near 1, sinh and tanh near 0) or lacks (expm1, log1p):
// relative errors, against double precision, at arguments where an absolute accuracy is not enough.
#include <amp.h>
#include <amp_math.h>
#include <cmath>
#include <cstdio>
#include <vector>
using namespace concurrency;
namespace m = concurrency::precise_math;

int main() {
  const float in[] = {1e-30f, -1e-30f, 1e-7f, -1e-7f, 3e-3f, -3e-3f, 0.3f, -0.3f, 0.49f, -0.49f, 0.7f, -0.7f,
                      0.999999f, 1.000001f, 1.01f, 1.9f};
  const int N = sizeof(in) / sizeof(in[0]), F = 10;
  std::vector<float> a(in, in + N), out(N * F);
  {
    array_view<const float, 1> x(N, a);
    array_view<float, 2> o(N, F, out);
    o.discard_data();
    parallel_for_each(x.extent, [=](index<1> i) restrict(amp) {
      const float v = x[i], p = m::fabs(v);
      o(i[0], 0) = m::log(p);
      o(i[0], 1) = m::log2(p);
      o(i[0], 2) = m::log10(p);
      o(i[0], 3) = m::log1p(v > -1.0f ? v : p);
      o(i[0], 4) = m::expm1(v);
      o(i[0], 5) = m::sinh(v);
      o(i[0], 6) = m::tanh(v);
      o(i[0], 7) = m::asinh(v);
      o(i[0], 8) = m::atanh(p < 0.9f ? v : 0.25f);
      o(i[0], 9) = m::erfinv(p < 0.9f ? v : 0.25f) / m::erfinv(1e-3f);
    });
    o.synchronize();
  }
  const char *names[F] = {"log", "log2", "log10", "log1p", "expm1", "sinh", "tanh", "asinh", "atanh", "erfinv"};
  int bad = 0;
  for (int i = 0; i < N; i++) {
    const double v = in[i], p = std::fabs(v), q = p < 0.9 ? v : 0.25;
    // erfinv(q) / erfinv(1e-3): q / 1e-3 near 0, else checked through erf
    const double want[F - 1] = {std::log(p), std::log2(p), std::log10(p), std::log1p(v > -1 ? v : p), std::expm1(v),
                                std::sinh(v), std::tanh(v), std::asinh(v), std::atanh(q)};
    for (int f = 0; f < F; f++) {
      double got = out[i * F + f], w = f < F - 1 ? want[f] : q;
      if (f == F - 1) got = std::erf(got * 0.00088622715748);  // erfinv(1e-3)
      if (std::fabs(got - w) > 1e-5 * std::fabs(w)) {
        std::printf("%s(%g): got %g want %g\n", names[f], v, got, w);
        bad++;
      }
    }
  }
  std::printf(bad ? "accuracy FAIL %d\n" : "accuracy ok\n", bad);
  return bad != 0;
}
