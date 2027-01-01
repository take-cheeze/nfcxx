// High halves of products of two values of 16 bits (tools/pathb-cg, pmulhw and pmulhuw). Where a factor can be anything else (more bits,
// one with a sign and one without), a lane of 2 bytes would give another result: those loops are here too. tests/vectorize/mulh.sh.
#include <stdint.h>
#include <stdio.h>

#define N 1003
static int16_t A[N], B[N], C[N], D[N];
static uint16_t U[N], V[N];
static int32_t P[N], Q[N];
static int16_t o[N];

#define ARRAYS const int16_t *a, const int16_t *b, const int16_t *c, const int16_t *e, const uint16_t *u, const uint16_t *v, const int32_t *p, const int32_t *q
#define LOOP(name, expr) \
  __attribute__((noinline)) static void name(int16_t *restrict d, ARRAYS, int16_t k, int32_t w, int n) { \
    for (int i = 0; i < n; i++) d[i] = (int16_t)(expr); \
  }
// two of 16 bits with a sign, of each lane or one for all; rounded down, with a shift past the high half, and sums that wrap
LOOP(ss, ((int32_t)a[i] * b[i]) >> 16)
LOOP(sk, ((int32_t)a[i] * (int16_t)w) >> 16)
LOOP(ks, ((int16_t)(w >> 1) * (int32_t)a[i]) >> 19)
LOOP(sum, (int16_t)((int16_t)(((int32_t)a[i] * b[i]) >> 16) + (int16_t)(((int32_t)c[i] * e[i]) >> 16) + 6) >> 3)
LOOP(uu, ((uint32_t)u[i] * v[i]) >> 16)
// factors with more than 16 bits, of different signs, or a sum that left 16 bits
LOOP(wide, (p[i] * q[i]) >> 16)
LOOP(widek, ((int32_t)a[i] * w) >> 16)
LOOP(su, ((int32_t)a[i] * u[i]) >> 16)
LOOP(grown, ((int32_t)(a[i] + b[i]) * c[i]) >> 16)

// divisions of values of 16 bits by constants, some of whose inverses have 17 bits (the upper one is added)
LOOP(d3, u[i] / 3)
LOOP(d7, u[i] / 7)
LOOP(d49, (uint16_t)(u[i] + v[i]) / 49)
LOOP(d49u, (uint32_t)u[i] / 49u)
LOOP(d641, u[i] / 641 + v[i] / 19)

static uint64_t fold(uint64_t s, int16_t x) { return (s ^ (uint16_t)x) * 1099511628211u; }

int main(void) {
  static const int32_t edge[] = {0, 1, -1, 32767, -32768, 32768, 65535, -65536, 46340, 12345};
  uint32_t r = 7;
  for (int i = 0; i < N; i++) {
    int32_t x[8];
    for (int j = 0; j < 8; j++) r = r * 1103515245u + 12345u, x[j] = r & 1 ? edge[(r >> 8) % 10] : (int32_t)(r >> 8);
    A[i] = (int16_t)x[0], B[i] = (int16_t)x[1], C[i] = (int16_t)x[2], D[i] = (int16_t)x[3];
    U[i] = (uint16_t)x[4], V[i] = (uint16_t)x[5];
    P[i] = x[6] % 46340, Q[i] = x[7] % 46340;
  }
  typedef void (*loop)(int16_t *restrict, ARRAYS, int16_t, int32_t, int);
  static const loop f[] = {ss, sk, ks, sum, uu, wide, widek, su, grown, d3, d7, d49, d49u, d641};
  uint64_t s = 1;
  for (size_t j = 0; j < sizeof f / sizeof *f; j++)
    for (int n = N - 40; n <= N; n += 13) {
      f[j](o, A, B, C, D, U, V, P, Q, -32768, 46341, n);
      for (int i = 0; i < n; i++) s = fold(s, o[i]);
      f[j](o, A, B, C, D, U, V, P, Q, 23170, -40000, n);
      for (int i = 0; i < n; i++) s = fold(s, o[i]);
    }
  // every x of 16 bits
  static uint16_t all[65536];
  static int16_t q[65536];
  for (int i = 0; i < 65536; i++) all[i] = (uint16_t)i;
  static const loop g[] = {d3, d7, d49, d49u, d641};
  for (size_t j = 0; j < sizeof g / sizeof *g; j++) {
    g[j](q, A, B, C, D, all, all + 0, P, Q, 0, 0, 65536);
    for (int i = 0; i < 65536; i++) s = fold(s, q[i]);
  }
  printf("%llu\n", (unsigned long long)s);
  return 0;
}
