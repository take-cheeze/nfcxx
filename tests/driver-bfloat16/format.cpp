// <format> of C++23 names std::bfloat16_t, std::float32_t and std::float64_t (GCC 16)
#include <cstdio>
#include <format>
#include <stdfloat>
int main() {
  std::puts(std::format("{} {:.2f} {} {:>5}", 1, 2.5, "x", 'c').c_str());
  std::float32_t f = 1.5f32;
  std::float64_t d = f * 2.0f64;
  std::printf("%g %g\n", (double)f, (double)d);
}
