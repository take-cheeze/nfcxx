// par_unseq on a processor (scripts/stdpar-build.rb --target=cpu or hexagon): the C library's math in a loop, in both precisions,
// against the host's own results. A GPU's loops have only the few functions that its instructions give.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <execution>
#include <vector>

template <class T, class F> static int check(const char *name, const std::vector<T> &x, F f, T tolerance) {
  std::vector<T> got(x.size());
  std::transform(std::execution::par_unseq, x.begin(), x.end(), got.begin(), f);
  int wrong = 0;
  for (size_t i = 0; i < x.size(); i++) {
    const T want = f(x[i]);
    const bool same = std::isnan(want) ? std::isnan(got[i]) : std::fabs(got[i] - want) <= tolerance * std::fmax(T(1), std::fabs(want));
    if (!same && wrong++ == 0) std::printf("%s(%g): %.17g, not %.17g\n", name, (double)x[i], (double)got[i], (double)want);
  }
  return wrong;
}

int main() {
  const size_t n = 70000;
  std::vector<double> d(n);
  std::vector<float> s(n);
  for (size_t i = 0; i < n; i++) d[i] = -3.0 + 6.5 * (double)i / (double)n, s[i] = (float)d[i];
  int wrong = 0;
#define D(name, expr) wrong += check<double>(name, d, [](double x) { return (double)(expr); }, 1e-12)
#define S(name, expr) wrong += check<float>(name, s, [](float x) { return (float)(expr); }, 2e-6f)
  D("exp", std::exp(x)); D("exp2", std::exp2(x)); D("expm1", std::expm1(x)); D("log", std::log(x + 3.5)); D("log2", std::log2(x + 3.5));
  D("log10", std::log10(x + 3.5)); D("log1p", std::log1p(x + 3.5)); D("sin", std::sin(x)); D("cos", std::cos(x)); D("tan", std::tan(x * 0.4));
  D("asin", std::asin(x * 0.25)); D("acos", std::acos(x * 0.25)); D("atan", std::atan(x)); D("sinh", std::sinh(x)); D("cosh", std::cosh(x));
  D("tanh", std::tanh(x)); D("cbrt", std::cbrt(x)); D("erf", std::erf(x)); D("erfc", std::erfc(x)); D("round", std::round(x * 7));
  D("pow", std::pow(x + 3.5, 1.7)); D("atan2", std::atan2(x, 1.5)); D("hypot", std::hypot(x, 2.0)); D("fmod", std::fmod(x, 0.7));
  D("copysign", std::copysign(2.0, x));
  S("expf", std::exp(x)); S("exp2f", std::exp2(x)); S("expm1f", std::expm1(x)); S("logf", std::log(x + 3.5f)); S("log2f", std::log2(x + 3.5f));
  S("log10f", std::log10(x + 3.5f)); S("log1pf", std::log1p(x + 3.5f)); S("sinf", std::sin(x)); S("cosf", std::cos(x)); S("tanf", std::tan(x * 0.4f));
  S("asinf", std::asin(x * 0.25f)); S("acosf", std::acos(x * 0.25f)); S("atanf", std::atan(x)); S("sinhf", std::sinh(x)); S("coshf", std::cosh(x));
  S("tanhf", std::tanh(x)); S("cbrtf", std::cbrt(x)); S("erff", std::erf(x)); S("erfcf", std::erfc(x)); S("roundf", std::round(x * 7));
  S("powf", std::pow(x + 3.5f, 1.7f)); S("atan2f", std::atan2(x, 1.5f)); S("hypotf", std::hypot(x, 2.0f)); S("fmodf", std::fmod(x, 0.7f));
  S("copysignf", std::copysign(2.0f, x));
  std::printf("stdpar math: %d wrong\n", wrong);
  return wrong != 0;
}
