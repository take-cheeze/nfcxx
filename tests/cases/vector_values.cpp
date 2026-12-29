// EXPECT: 0
// Plain operations on 16-byte GNU vectors of integers, which tools/pathb-cg makes SSE2 instructions on values in
// registers on x86-64 (vval.cpp; the helpers of docs/notes/pathb-vectors.md elsewhere). Each result is compared with
// the same operation on the elements: all lane sizes, the comparisons with and without a sign, a vector that lives
// across a call, one that a loop carries, one that only some paths store to, a destination that is an operand, and
// the forms of a scanner (a byte in all lanes, a load from a string, the halves of the mask).
#include <string.h>
typedef signed char i8x16 __attribute__((vector_size(16)));
typedef unsigned char u8x16 __attribute__((vector_size(16)));
typedef short i16x8 __attribute__((vector_size(16)));
typedef unsigned short u16x8 __attribute__((vector_size(16)));
typedef int i32x4 __attribute__((vector_size(16)));
typedef unsigned u32x4 __attribute__((vector_size(16)));
typedef long long i64x2 __attribute__((vector_size(16)));
typedef unsigned long long u64x2 __attribute__((vector_size(16)));

static int fails;
static unsigned long long seed = 0x9e3779b97f4a7c15ull;
__attribute__((noinline)) static unsigned long long rnd() {
  seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
  return seed;
}
template <class V> static V fill() {
  V v;
  unsigned long long w[2] = {rnd(), rnd()};
  if ((rnd() & 3) == 0) w[1] = w[0];   // equal lanes are common in what a comparison sees
  memcpy(&v, w, 16);
  return v;
}
template <class V, class E> static void arith() {
  const unsigned n = 16 / sizeof(E);
  for (int round = 0; round < 50; round++) {
    V a = fill<V>(), b = fill<V>();
    if (round & 1) b[round % n] = a[round % n];
    V s = a + b, d = a - b, x = a & b, o = a | b, e = a ^ b, c = ~a, g = -a;
    auto eq = a == b, ne = a != b, gt = a > b, lt = a < b, ge = a >= b, le = a <= b;
    for (unsigned k = 0; k < n; k++) {
      if (s[k] != (E)(a[k] + b[k]) || d[k] != (E)(a[k] - b[k]) || x[k] != (E)(a[k] & b[k]) || o[k] != (E)(a[k] | b[k]) ||
          e[k] != (E)(a[k] ^ b[k]) || c[k] != (E)~a[k] || g[k] != (E)(0 - (unsigned long long)a[k]))
        fails |= 1;
      if (eq[k] != (a[k] == b[k] ? -1 : 0) || ne[k] != (a[k] != b[k] ? -1 : 0) || gt[k] != (a[k] > b[k] ? -1 : 0) ||
          lt[k] != (a[k] < b[k] ? -1 : 0) || ge[k] != (a[k] >= b[k] ? -1 : 0) || le[k] != (a[k] <= b[k] ? -1 : 0))
        fails |= 2;
    }
  }
}

__attribute__((noinline)) static int opaque(int x) { return (int)(rnd() & 0) + x; }

// a vector that lives across a call, and one that a loop carries
__attribute__((noinline)) static int across(const unsigned char *p, int n) {
  u8x16 acc = {};
  u8x16 one;
  memset(&one, 1, 16);
  for (int i = 0; i < n; i++) {
    u8x16 v;
    memcpy(&v, p + 16 * i, 16);
    int k = opaque(i);
    acc = acc + (v ^ one);
    if (k != i) return -1;
  }
  int sum = 0;
  for (int k = 0; k < 16; k++) sum += acc[k];
  return sum;
}

// a vector that only some paths store to before it is read
__attribute__((noinline)) static int some(int n, i32x4 start) {
  i32x4 v;
  i32x4 step = {1, 2, 3, 4};
  if (n > 0) v = start;
  for (int i = 0; i < n; i++) v = v + step;
  return n > 0 ? v[0] + v[1] + v[2] + v[3] : 7;
}

// the destination is an operand, through a pointer
__attribute__((noinline)) static void self(i32x4 *p, const i32x4 *q) {
  *p = *p + *q;
  *p = *p ^ *p;
  *p = *p - *q;
}

// a scanner: the place of the first byte B in the N bytes at P, or N
static inline i8x16 splat(unsigned char ub) {
  const signed char b = (signed char)ub;
  return i8x16{b, b, b, b, b, b, b, b, b, b, b, b, b, b, b, b};
}
static inline i8x16 load(const unsigned char *p) {
  i8x16 v;
  memcpy(&v, p, 16);
  return v;
}
template <class V> static inline bool any(V v) {
  unsigned long long lanes[2];
  memcpy(lanes, &v, 16);
  return (lanes[0] | lanes[1]) != 0;
}
template <class V> static inline unsigned long first(V v, unsigned long base) {
  unsigned long long lanes[2];
  memcpy(lanes, &v, 16);
  if (lanes[0] != 0) return base + ((unsigned long)__builtin_ctzll(lanes[0]) >> 3);
  return base + 8 + ((unsigned long)__builtin_ctzll(lanes[1]) >> 3);
}
__attribute__((noinline)) static unsigned long scan(const unsigned char *p, unsigned long n, unsigned char b0, unsigned char b1) {
  const i8x16 v0 = splat(b0), v1 = splat(b1);
  unsigned long i = 0;
  while (i + 32 <= n) {
    const i8x16 c0 = load(p + i), c1 = load(p + i + 16);
    const auto m0 = (c0 == v0) | (c0 == v1), m1 = (c1 == v0) | (c1 == v1);
    if (any(m0 | m1)) {
      if (any(m0)) return first(m0, i);
      return first(m1, i + 16);
    }
    i += 32;
  }
  for (; i < n; i++)
    if (p[i] == b0 || p[i] == b1) return i;
  return n;
}

int main() {
  arith<i8x16, signed char>();
  arith<u8x16, unsigned char>();
  arith<i16x8, short>();
  arith<u16x8, unsigned short>();
  arith<i32x4, int>();
  arith<u32x4, unsigned>();
  arith<i64x2, long long>();
  arith<u64x2, unsigned long long>();

  unsigned char buf[200];
  for (int i = 0; i < 200; i++) buf[i] = (unsigned char)(i * 7 + 3);
  int want = 0;
  {
    // (the sums of each lane wrap as bytes)
    unsigned char acc[16] = {};
    for (int i = 0; i < 5; i++)
      for (int k = 0; k < 16; k++) acc[k] = (unsigned char)(acc[k] + (buf[16 * i + k] ^ 1));
    for (int k = 0; k < 16; k++) want += acc[k];
  }
  if (across(buf, 5) != want) fails |= 4;

  i32x4 st = {10, 20, 30, 40};
  if (some(3, st) != 100 + 3 * 10 || some(0, st) != 7) fails |= 8;

  i32x4 a = {1, 2, 3, 4}, b = {5, 6, 7, 8};
  self(&a, &b);
  if (a[0] != -5 || a[1] != -6 || a[2] != -7 || a[3] != -8) fails |= 16;
  self(&b, &b);
  if (b[0] != 0 || b[3] != 0) fails |= 16;

  unsigned char text[150];
  for (unsigned long at = 0; at <= 140; at += 1) {
    for (unsigned long n = at ? at - 1 : 0; n <= 141 && n <= at + 40; n += 13) {
      memset(text, 'x', sizeof text);
      text[at] = at & 1 ? 'a' : 'b';
      const unsigned long got = scan(text + 1, n, 'a', 'b'), exp = at >= 1 && at - 1 < n ? at - 1 : n;
      if (got != exp) fails |= 32;
    }
  }
  return fails;
}
