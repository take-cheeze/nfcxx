// EXPECT: 0
// OUT: 1311768467463790320 -81985529216486895 2400959708
// OUT: 9223372036854775807 -9223372036854775808 18446744073709551615
// OUT: 3 -3 1 -1 -3 3
// 64-bit arithmetic on byte cells: products, quotients, shifts and comparisons at the extremes of each width.
#include <cstdio>
#include <climits>
static volatile long long a = 0x123456789abcdef0LL, b = -0x123456789abcdefLL;
static volatile unsigned u = 0x8f1bbcdcu;
int main() {
  int bad = 0;
  printf("%lld %lld %u\n", (long long)a, (long long)b, (unsigned)u);
  printf("%lld %lld %llu\n", LLONG_MAX, LLONG_MIN, ULLONG_MAX);
  volatile int x = 10, y = 3, z = -10;
  printf("%d %d %d %d %d %d\n", x / y, z / y, x % y, z % y, x / -y, z / -y);
  if (a * 3 != 0x369d0369d0369cd0LL) bad |= 1;
  if ((unsigned long long)a / 1000003 != 1311764532170ULL) bad |= 2;
  if ((unsigned long long)a % 1000003 != 1311768467463790320ULL % 1000003) bad |= 4;
  if ((a >> 60) != 1 || (b >> 63) != -1 || ((unsigned long long)b >> 63) != 1) bad |= 8;
  if ((1ULL << 63) == 0 || (u << 4) != 0xf1bbcdc0u) bad |= 16;
  if (!(b < a) || (unsigned long long)b < (unsigned long long)a) bad |= 32;
  unsigned char c = 250; c += 10;
  signed char s = 127; s = (signed char)(s + 1);
  short h = 32767; h = (short)(h + 1);
  if (c != 4 || s != -128 || h != -32768) bad |= 64;
  if ((~0u >> 31) != 1 || (a & 0xff) != 0xf0 || (a | 1) != a + 1 || (a ^ a) != 0) bad |= 128;
  return bad;
}
