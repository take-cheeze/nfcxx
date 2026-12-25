// EXPECT: 42
// The classifications of <cmath> are right at the borders and raise no floating-point exception, an infinity's too (IEEE 754, 5.7.2).
// They were made with x - x, which is an invalid operation when x is infinite.
#include <cfenv>
#include <cmath>
#include <limits>

template <class T> __attribute__((noinline)) int classify(T x) {
  return std::isfinite(x) + 2 * std::isinf(x) + 4 * std::isnan(x) + 8 * std::isnormal(x) + 16 * std::signbit(x);
}
template <class T> static int check() {
  using L = std::numeric_limits<T>;
  volatile T in[] = {T(1), T(0), -T(0), L::max(), L::lowest(), L::min(), -L::min(), L::denorm_min(), L::infinity(), -L::infinity(), L::quiet_NaN()};
  const int want[] = {9, 1, 17, 9, 25, 9, 25, 1, 2, 18, 4};
  std::feclearexcept(FE_ALL_EXCEPT);
  for (int i = 0; i < 11; i++) {
    T x = in[i];
    if (classify(x) != want[i]) return i + 1;
    if (std::fetestexcept(FE_INVALID | FE_DIVBYZERO | FE_OVERFLOW)) return i + 21;
  }
  return 0;
}
int main() {
  if (int r = check<float>()) return r;
  if (int r = check<double>()) return r + 60;
  if (int r = check<long double>()) return r + 120;
  return 42;
}
