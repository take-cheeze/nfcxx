#include <limits>
#include <cstdio>
#include <cstring>
#include <cstdint>
template <class U, class T> void p(const char *n, T v) { U u; memcpy(&u, &v, sizeof u); printf("%s %llx\n", n, (unsigned long long)u); }
static const double cd = std::numeric_limits<double>::signaling_NaN();
static const float cf = __builtin_nansf("");
double gd = __builtin_nans("0x123");
int main() {
  p<uint64_t>("sd", std::numeric_limits<double>::signaling_NaN());
  p<uint32_t>("sf", std::numeric_limits<float>::signaling_NaN());
  p<uint64_t>("bd", __builtin_nans(""));
  p<uint32_t>("bf", __builtin_nansf(""));
  p<uint64_t>("qd", std::numeric_limits<double>::quiet_NaN()); p<uint32_t>("qf", __builtin_nanf("0x55"));
}
