// Every algorithm of lib/stdpar against its sequential result, on heap, stack and vector memory. Prints "stdpar algo: 0 wrong".
#include <algorithm>
#include <cmath>
#include <cfenv>
#include <cstdio>
#include <cstdlib>
#include <execution>
#include <numeric>
#include <vector>

struct Vec3 { double x, y, z; };
struct Add3 { Vec3 operator()(const Vec3 &a, const Vec3 &b) const { return {a.x + b.x, a.y + b.y, a.z + b.z}; } };
static const int table[8] = {3, 1, 4, 1};   // zeros at the end, and only the loop names it
static int wrong = 0;
int shadowed = 7;   // a mutable global no loop names: a local of the same name is not it
#define CHECK(c) do { if (!(c)) wrong++, std::printf("wrong: line %d\n", __LINE__); } while (0)

template <class T> void scale(T *p, std::size_t n, T a) {   // a lambda in a function template: an instance per T
  std::for_each(std::execution::par_unseq, p, p + n, [a](T &v) { v *= a; });
}

int main() {
  feenableexcept(FE_DIVBYZERO | FE_INVALID | FE_OVERFLOW);   // as a solver does: loading the kernels must not trap
  const auto par = std::execution::par_unseq;
  const std::size_t n = 100003;
  std::vector<double> x(n), y(n), z(n);
  for (std::size_t i = 0; i < n; i++) x[i] = (double)(i % 1000), y[i] = (double)(i % 7);
  double *xp = x.data(), *zp = z.data();

  std::transform(par, x.begin(), x.end(), y.begin(), z.begin(), [](double a, double b) { return 2 * a + b; });
  for (std::size_t i = 0; i < n; i++) if (z[i] != 2 * x[i] + y[i]) { CHECK(!"binary transform"); break; }
  std::transform(par, x.begin(), x.end(), z.begin(), [](double a) { return std::sqrt(a) + std::fabs(-a); });
  for (std::size_t i = 0; i < n; i++) if (std::fabs(z[i] - (std::sqrt(x[i]) + x[i])) > 1e-12) { CHECK(!"unary transform"); break; }
  std::fill(par, z.begin(), z.end(), 3.5);
  CHECK(z.front() == 3.5 && z.back() == 3.5 && std::count(z.begin(), z.end(), 3.5) == (long)n);
  CHECK(std::fill_n(par, z.begin(), 10, 1.0) == z.begin() + 10 && z[9] == 1.0 && z[10] == 3.5);
  CHECK(std::copy(par, x.begin(), x.end(), z.begin()) == z.end() && z == x);
  CHECK(std::for_each_n(par, zp, n, [](double &v) { v += 1; }) == zp + n && z[n - 1] == x[n - 1] + 1);
  scale(zp, n, 2.0);
  CHECK(z[5] == 2 * (x[5] + 1));
  std::vector<float> f(2000, 1.5f);
  scale(f.data(), f.size(), 4.0f);
  CHECK(f[1999] == 6.0f);

  long long want = 0;
  double dot = 0;
  for (std::size_t i = 0; i < n; i++) want += (long long)x[i], dot += x[i] * y[i];
  CHECK(std::reduce(par, x.begin(), x.end()) == (double)want);
  CHECK(std::reduce(par, x.begin(), x.end(), 5.0) == (double)want + 5);
  CHECK(std::reduce(par, x.begin(), x.end(), -1.0, [](double a, double b) { return a > b ? a : b; }) == 999);
  CHECK(std::transform_reduce(par, x.begin(), x.end(), y.begin(), 0.0) == dot);
  CHECK(std::transform_reduce(par, x.begin(), x.end(), 0.0, std::plus<>(), [xp](double v) { return v - xp[0]; }) == (double)want);
  CHECK(std::reduce(par, x.begin(), x.begin() + 3) == 3);
  CHECK(std::reduce(par, x.begin(), x.begin(), 7.0) == 7);

  std::vector<Vec3> v(5000, Vec3{1, 2, 3});
  const Vec3 s = std::reduce(par, v.begin(), v.end(), Vec3{0, 0, 0}, Add3{});
  CHECK(s.x == 5000 && s.y == 10000 && s.z == 15000);

  double local[2048] = {};   // a stack array, reached through a pointer in the closure
  double *lp = local;
  const double *yp = y.data();
  std::for_each_n(par, local, 2048, [lp, yp](double &e) { e = yp[&e - lp] + 1; });
  CHECK(local[13] == y[13] + 1 && local[2047] == y[2047] + 1);

  std::vector<int> t(1000);   // a constant table of the program, read by the loop
  int *tp = t.data();
  std::for_each(par, t.begin(), t.end(), [tp](int &e) { e = table[(&e - tp) % 4]; });
  CHECK(t[2] == 4 && t[999] == 1);

  // the math the device has instructions for
  std::vector<double> m(4096);
  double *mp = m.data();
  std::for_each(par, m.begin(), m.end(), [mp](double &e) {
    const double v = 0.37 * (double)(&e - mp) - 500.25;
    e = std::floor(v) + 3 * std::ceil(v) + 5 * std::trunc(v) + 7 * std::rint(v) + std::fma(v, v, 1.0) +
        std::fmin(v, 2.0) + std::fmax(v, -2.0) + std::fabs(v) + std::sqrt(std::fabs(v));
  });
  for (std::size_t i = 0; i < m.size(); i++) {
    const double v = 0.37 * (double)i - 500.25;
    const double e = std::floor(v) + 3 * std::ceil(v) + 5 * std::trunc(v) + 7 * std::rint(v) + std::fma(v, v, 1.0) +
                     std::fmin(v, 2.0) + std::fmax(v, -2.0) + std::fabs(v) + std::sqrt(std::fabs(v));
    if (std::fabs(m[i] - e) > 1e-9) { CHECK(!"math"); break; }
  }

  // large allocations are managed memory, small ones are not, and both free: reused blocks, over-aligned types, many sizes
  struct alignas(64) Wide { double d[8]; };
  for (int round = 0; round < 3; round++)
    for (std::size_t m : {10u, 8192u, 100000u, 300000u}) {
      std::vector<double> a(m, 1.0);
      std::vector<Wide> w(m / 8 + 1);
      double *ap = a.data();
      std::for_each(par, a.begin(), a.end(), [ap](double &e) { e += (double)(&e - ap); });
      CHECK(a[m - 1] == (double)m && std::reduce(par, a.begin(), a.end()) == (double)m * (double)(m + 1) / 2);
      CHECK(reinterpret_cast<std::size_t>(w.data()) % 64 == 0);
    }

  // function objects whose operator() is not const, as the standard allows (OpenFOAM's have it)
  struct Twice { double operator()(double v) { return 2 * v; } };
  struct Max { double operator()(double p, double q) { return p > q ? p : q; } };
  std::transform(par, x.begin(), x.end(), z.begin(), Twice{});
  CHECK(z[999] == 1998 && std::reduce(par, z.begin(), z.end(), 0.0, Max{}) == 1998);

  // the qualifiers nvc++ takes in ordinary C++
  std::transform(par, x.begin(), x.end(), z.begin(), [] __host__ __device__(double v) { return v + 1; });
  CHECK(z[999] == 1000);

  std::transform(par, x.begin(), x.end(), z.begin(), [](double v) {
    double shadowed = v * 2;
    return shadowed + 1;
  });
  CHECK(z[999] == 1999 && shadowed == 7);

  // a policy passed by value, as a generic lambda gets it: a non-const lvalue, and a temporary
  auto by_value = [&](auto policy) {
    std::fill(policy, z.begin(), z.end(), 1.0);
    std::copy(policy, x.begin(), x.end(), z.begin());
    return std::transform_reduce(policy, z.begin(), z.end(), 0.0, std::plus<>(), [](double v) { return v; });
  };
  double sum = 0;
  for (double v : x) sum += v;
  CHECK(by_value(std::execution::par_unseq) == sum);
  auto temporary = std::execution::par_unseq;
  CHECK(std::reduce(std::move(temporary), z.begin(), z.end()) == sum);

  std::vector<long> neg(1000, -3);
  std::for_each(par, neg.begin(), neg.end(), [](long &v) { v = std::abs(v) + std::abs((int)v); });
  CHECK(neg[999] == 6 && fegetexcept() == (FE_DIVBYZERO | FE_INVALID | FE_OVERFLOW));

  std::printf("stdpar algo: %d wrong\n", wrong);
  return wrong != 0;
}
