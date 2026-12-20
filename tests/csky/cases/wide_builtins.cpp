// EXPECT: 0
// The 64-bit overflow and bit builtins where long is 32 bits.
#include <stdint.h>
__attribute__((noinline)) static int mul(int64_t a, int64_t b, int64_t *r) { return __builtin_mul_overflow(a, b, r); }
int main() {
  volatile int a = -5, b = 7, c = 100000;
  int64_t p;
  if (mul(a, b, &p) || p != -35 || p / 3 != -11) return 1;
  if (mul(c, c, &p) || p != 10000000000LL) return 2;
  if (!mul(p, p, &p)) return 3;
  if (__builtin_add_overflow((int64_t)c, (int64_t)a, &p) || p != 99995) return 4;
  volatile unsigned long long u = 0x100000000ULL;
  if (__builtin_clzll(u) != 31 || __builtin_ctzll(u) != 32 || __builtin_popcountll(u | 1) != 2) return 5;
  int q;
  if (!__builtin_mul_overflow(c, c, &q)) return 6;
  return 0;
}
