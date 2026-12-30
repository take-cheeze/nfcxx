/* Loops with 64-bit arithmetic, which -mprefer-vector-width=512 builds with zmm registers for it (pathb-cg -Yz): every count of
   iterations, arrays that overlap, and loops that must stay as they are. */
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

enum { N = 200 };
static int32_t a[N + 16], c[N + 16], e[N + 16], d[N + 16];
static int16_t h[N + 16];
static uint8_t b[N + 16], o[N + 16];
static int64_t q[N + 16], r[N + 16];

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
  }
  printf("%016llx\n", (unsigned long long)hash);
  return 0;
}
