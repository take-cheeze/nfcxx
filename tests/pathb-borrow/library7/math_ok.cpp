// EXIT: 0
// The <math.h> functions over scalars read and write no program memory (their errno is a slot no local reaches).
#include <cmath>
static double f(double x, float y, int n) {
  double r = std::sqrt(x) + std::sin(x) + std::cos(x) + std::atan2(x, 2.0) + std::pow(x, 3.0) + std::exp(x) + std::log(x + 1.0);
  r += std::fmod(x, 2.0) + std::hypot(x, 1.0) + std::round(x) + std::cbrt(x) + std::fmax(x, 1.0) + std::ldexp(x, n);
  r += (double)std::lround(x) + (double)std::sqrt(y) + (double)std::pow(y, 2.0f) + (double)std::fmin(y, 1.0f);
  return r;
}
int main(int argc, char **) { return (int)f((double)argc, 1.5f, argc); }
