/* Loops that -mprefer-vector-width=512 builds with zmm registers: of 64-bit arithmetic (pathb-cg -Yz) and, with AVX-512 BW, of integers in
   smaller lanes (-Yw), and one of floats, which stays in 32 bytes. Every count of iterations, arrays that overlap, and loops that must stay as they are. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define NOINLINE __attribute__((noinline))

/* a product of 64 bits, shifts with a sign and without, a narrowing store */
NOINLINE void scale(int32_t *d, const int32_t *a, int32_t k, int n) {
  for (int i = 0; i < n; i++) {
    int64_t t = ((int64_t)(a[i] + k) * 950314461429ll + 2147483648ll) >> 32;
    int64_t u = (t * t + 134217728) >> 28;
    d[i] = (int32_t)((t * -3355443 + u * 335544 + 4503599761588224ll) >> 28);
  }
}
/* bytes and halves widened to 64 bits, a choice of 64-bit values, two stores */
NOINLINE void mix(uint8_t *d, int32_t *e, const int16_t *a, const uint8_t *b, const int32_t *c, int n) {
  for (int i = 0; i < n; i++) {
    int64_t x = (int64_t)a[i] * c[i], y = (int64_t)b[i] * 100003;
    int64_t z = c[i] > 0 ? x + y : x - y;
    d[i] = (uint8_t)((z ^ (z & 0xff00)) >> 7);
    e[i] = (int32_t)(-z >> 11);
  }
}
/* unsigned values */
NOINLINE void high(uint32_t *d, const uint32_t *a, const uint32_t *b, int n) {
  for (int i = 0; i < n; i++) d[i] = (uint32_t)(((uint64_t)a[i] * b[i] + a[i]) >> 29) | (a[i] >> 3);
}
/* must keep 32 bytes: 64-bit loads and stores */
NOINLINE void whole(int64_t *d, const int64_t *a, int n) {
  for (int i = 0; i < n; i++) d[i] = a[i] * 3 + 1;
}
/* a sum: must keep 32 bytes */
NOINLINE int64_t sum(const int32_t *a, int n) {
  int64_t s = 0;
  for (int i = 0; i < n; i++) s += (int64_t)a[i] * 7;
  return s;
}

/* bytes: sums, differences, minima, maxima, comparisons and choices between them */
NOINLINE void octets(uint8_t *d, const uint8_t *a, const uint8_t *b, int n) {
  for (int i = 0; i < n; i++) {
    uint8_t hi = a[i] > b[i] ? a[i] : b[i], lo = a[i] > b[i] ? b[i] : a[i];
    d[i] = (uint8_t)((uint8_t)(hi - lo) > 30 ? lo : (a[i] == b[i] ? 1 : hi) ^ 5);
  }
}
/* bytes widened to halves and back: products, shifts, a signed comparison */
NOINLINE void halves(uint8_t *d, int16_t *e, const uint8_t *a, const int16_t *b, int n) {
  for (int i = 0; i < n; i++) {
    int16_t x = (int16_t)(a[i] * 57 + b[i]), y = (int16_t)(x >> 3);
    e[i] = y < b[i] ? y : (int16_t)(x << 2);
    d[i] = (uint8_t)(y > -100 ? y : a[i]);
  }
}
/* 32 bits: widening loads of 1 and 2 bytes, products, shifts, narrowing stores */
NOINLINE void words(uint8_t *d, uint16_t *e, int32_t *f, const uint8_t *a, const int16_t *b, const int32_t *c, int n) {
  for (int i = 0; i < n; i++) {
    int32_t x = a[i] * c[i] + b[i] * 100003, y = x > c[i] ? x >> 7 : c[i] - x;
    d[i] = (uint8_t)(y >> 5), e[i] = (uint16_t)y, f[i] = (int32_t)((uint32_t)x >> 9) + y;
  }
}
/* floats: conversions, comparisons, a choice, a product and rounding */
NOINLINE void reals(int32_t *d, float *e, const int16_t *a, const float *b, int n) {
  for (int i = 0; i < n; i++) {
    float x = (float)a[i] * 0.37f + b[i], y = x > 40.0f ? x - 40.0f : x * 0.5f;
    y = y != y || y >= 250.0f ? 250.0f : y;
    e[i] = y / 3.0f;
    d[i] = y > 100.0f || x < 0.0f ? a[i] : 7;
  }
}

enum { N = 200 };
static int32_t a[N + 16], c[N + 16], e[N + 16], d[N + 16];
static int16_t h[N + 16];
static uint8_t b[N + 16], o[N + 16];
static int64_t q[N + 16], r[N + 16];
static uint8_t b2[N + 16], o2[N + 16];
static int16_t h2[N + 16];
static float x[N + 16], z[N + 16];

static uint64_t hash;
static void take(const void *p, size_t n) {
  const unsigned char *s = p;
  while (n--) hash = hash * 131 + *s++;
}

int main(void) {
  uint32_t seed = 1;
  for (int i = 0; i < N + 16; i++) {
    seed = seed * 1103515245 + 12345;
    a[i] = (int32_t)seed >> 7;
    c[i] = (int32_t)(seed * 2654435761u) >> 12;
    h[i] = (int16_t)(seed >> 9);
    b[i] = (uint8_t)(seed >> 3);
    q[i] = (int64_t)seed * 40503 - (1ll << 40);
    b2[i] = (uint8_t)(seed >> 11);
    x[i] = (float)((int32_t)seed >> 22) * 0.75f;
  }
  for (int n = 0; n <= 70; n++) {
    memset(d, 0x55, sizeof d), memset(e, 0x55, sizeof e), memset(o, 0x55, sizeof o), memset(r, 0x55, sizeof r);
    scale(d + 1, a + 3, -n * 1000, n);
    take(d, sizeof d);
    mix(o + 1, e + 2, h + 1, b + 3, c + 5, n);
    take(o, sizeof o), take(e, sizeof e);
    high((uint32_t *)d, (const uint32_t *)a, (const uint32_t *)c, n);
    take(d, sizeof d);
    whole(r + 1, q + 2, n);
    take(r, sizeof r);
    int64_t s = sum(c + 1, n);
    take(&s, sizeof s);
    memset(o, 0x55, sizeof o), memset(o2, 0x55, sizeof o2), memset(h2, 0x55, sizeof h2), memset(z, 0x55, sizeof z);
    octets(o + 1, b + 3, b2 + 1, n);
    take(o, sizeof o);
    halves(o2 + 1, h2 + 1, b + 1, h + 3, n);
    take(o2, sizeof o2), take(h2, sizeof h2);
    words(o + 1, (uint16_t *)h2 + 2, d + 3, b + 1, h + 2, c + 3, n);
    take(o, sizeof o), take(h2, sizeof h2), take(d, sizeof d);
    reals(d + 3, z + 1, h + 2, x + 1, n);
    take(d, sizeof d), take(z, sizeof z);
  }
  /* the arrays overlap, by less and by more than a vector */
  for (int off = -20; off <= 20; off++) {
    memcpy(d, a, sizeof d);
    scale(d + 40, d + 40 + off, 17, 100);
    take(d, sizeof d);
    memcpy(e, c, sizeof e);
    mix(o, e + 40, h, b, e + 40 + off, 100);
    take(o, sizeof o), take(e, sizeof e);
    memcpy(d, a, sizeof d);
    high((uint32_t *)d + 40, (const uint32_t *)d + 40 + off, (const uint32_t *)c, 100);
    take(d, sizeof d);
    memcpy(o, b, sizeof o);
    octets(o + 40, o + 40 + off, b2, 120);
    take(o, sizeof o);
    memcpy(e, c, sizeof e);
    words(o, (uint16_t *)h2, e + 40, b, h, e + 40 + off, 100);
    take(o, sizeof o), take(h2, sizeof h2), take(e, sizeof e);
  }
  printf("%016llx\n", (unsigned long long)hash);
  return 0;
}
