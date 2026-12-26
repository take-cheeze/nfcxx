// std::bfloat16_t against g++'s (run.sh): every pattern's conversions, the operations on 100000 pairs, and constants
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <stdfloat>
using B = std::bfloat16_t;
static B b(unsigned h) { return std::bit_cast<B>((std::uint16_t)h); }
static unsigned u(B x) { return std::bit_cast<std::uint16_t>(x); }
static unsigned nan1(B x) { return x != x ? 0x7fc0 : u(x); }   // a NaN's sign and payload are not compared
static unsigned long long sum;
static void add(unsigned long long v) { sum = sum * 1099511628211ull + v; }
static void say(const char *what) { std::printf("%s %016llx\n", what, sum); sum = 0; }
__attribute__((noinline)) B pass(int, B x, double, B y) { return x < y ? y : x; }
template <class T> T load(const T &x) { T volatile const &v = x; return v; }
constexpr B third = 1.0bf16 / 3.0bf16, big = 1e38bf16, tiny = 1e-40bf16, minus = -0.0bf16;
static const B table[] = {1.5bf16, -2.25bf16, 3.1415926bf16, 65535.0bf16};
struct S { char c; B x; int i; } object = {'a', 0.1bf16, 3};
constexpr B third3 = third * 3.0bf16, hexa = 0x1.23456p3bf16, conv = (B)3.1415926f, down = (B)1.00390625, up = (B)1.0039062500000001, neg = (B)-1.0039062500000001, whole = (B)65537, tick = 1.0bf16 + 0.01bf16;
static_assert((B)(third * 3.0bf16) == 1.0bf16 && std::numeric_limits<B>::digits == 8);
int main() {
  for (B k : {third3, hexa, conv, down, up, neg, whole, tick, std::numeric_limits<B>::max(), std::numeric_limits<B>::denorm_min()}) std::printf("%x ", u(k));
  std::printf("\n");
  for (unsigned h = 0; h < 65536; h++) { double d = b(h); float f = b(h); if (d == d) { add(std::bit_cast<std::uint64_t>(d)); add(std::bit_cast<std::uint32_t>(f)); } else add(1); }
  say("to double, float");
  unsigned long long x = 88172645463325252ull;
  for (int i = 0; i < 100000; i++) {
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    B p = b(x & 65535), q = b(x >> 16 & 65535); if (i & 1) q = b((x & 65535) ^ (x >> 16 & 0xff));
    add(nan1(p + q)); add(nan1(p - q)); add(nan1(p * q)); add(nan1(p / q));
    add(p < q); add(p <= q); add(p == q); add(p != q); add(p > q); add(p >= q);
    double d = std::bit_cast<double>(x); add(nan1((B)d)); add(nan1((B)std::bit_cast<float>((std::uint32_t)x)));
    d = std::ldexp((double)(x & 0xfffff), (int)(x >> 20 & 255) - 150); add(u((B)d)); add(u((B)(long double)d));
    add(u((B)(long long)x)); add(u((B)x)); add(u((B)(int)x)); add(u((B)(short)x));
    if (std::abs((float)p) < 1e9f) add((unsigned long long)(long long)p);
    p = b(x & 0x7fff); if (p == p) { p += 1.0bf16; p *= q; add(nan1(p)); ++p; add(nan1(p)); add(!!p); add(nan1(-p)); }
  }
  say("operations");
  for (unsigned h = 0; h < 65536; h++) { add(std::isnan(b(h))); add(std::isinf(b(h))); add(std::isfinite(b(h))); add(std::isnormal(b(h))); add(std::signbit(b(h))); add(std::fpclassify(b(h))); }
  say("classes");
  std::printf("%x %x %x %x\n", u(third), u(big), u(tiny), u(minus));
  for (B t : table) std::printf("%x ", u(t));
  std::printf("%x %d %zu\n", u(object.x), object.i, sizeof(S));
  std::printf("%x %g %g\n", u(pass(1, 2.5bf16, 3.0, 2.0bf16)), (double)pass(1, 1.0bf16, 3.0, 7.0bf16), (double)(1.5bf16 + 2.0f));
}
