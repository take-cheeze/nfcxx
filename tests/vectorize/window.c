// Loops over many arrays, and divisions of small unsigned values, as the image filters have them (tools/pathb-cg/vec.cpp):
// up to 32 comparisons of arrays before the loop, and a division by a constant whose extension opt.cpp has taken away.
// Each result is printed as a sum: the same as gcc's scalar loops. tests/vectorize/window.sh.
#include <stdint.h>
#include <stdio.h>

#define N 1003
static uint8_t IN[16][N + 64], buf[2 * N + 256];
static uint16_t U[N];
static int16_t S[N];

// 16 arrays that could overlap the store
__attribute__((noinline)) static void sum16(uint8_t *d, const uint8_t *a, const uint8_t *b, const uint8_t *c, const uint8_t *e, const uint8_t *f,
                                            const uint8_t *g, const uint8_t *h, const uint8_t *i, const uint8_t *j, const uint8_t *k,
                                            const uint8_t *l, const uint8_t *m, const uint8_t *o, const uint8_t *p, const uint8_t *q,
                                            const uint8_t *r, int n) {
  for (int x = 0; x < n; x++)
    d[x] = (uint8_t)((a[x] + b[x] + c[x] + e[x] + f[x] + g[x] + h[x] + i[x] + j[x] + k[x] + l[x] + m[x] + o[x] + p[x] + q[x] + r[x]) / 16);
}
#define DIV(name, T, D) \
  __attribute__((noinline)) static void name(uint16_t *restrict d, const T *restrict a, int n) { \
    for (int x = 0; x < n; x++) d[x] = (uint16_t)(a[x] / D); \
  }
// values that are never negative (the sign of the signed division is 0), and ones that are
DIV(u9, uint16_t, 9)
DIV(u121, uint16_t, 121)
DIV(u641, uint16_t, 641)
DIV(u7u, uint16_t, 7u)
DIV(b25, uint8_t, 25)
DIV(s9, int16_t, 9)
DIV(s121, int16_t, 121)

static uint32_t h = 2166136261u;
static void sum(const void *p, size_t n) {
  for (const uint8_t *q = p; n--; q++) h = (h ^ *q) * 16777619u;
}
#define RUN16(dst) sum16(dst, IN[0], IN[1], IN[2], IN[3], IN[4], IN[5], IN[6], IN[7], IN[8], IN[9], IN[10], IN[11], IN[12], IN[13], IN[14], IN[15], N)

int main(void) {
  uint32_t r = 1;
  for (int k = 0; k < 16; k++)
    for (int x = 0; x < N + 64; x++) r = r * 1103515245u + 12345u, IN[k][x] = (uint8_t)(r >> 16);
  RUN16(buf);
  sum(buf, N);
  // the store over one of the inputs, ahead of it and behind it: the loop must see it
  for (int shift = -40; shift <= 40; shift += 5) {
    for (int x = 0; x < 2 * N + 256; x++) buf[x] = (uint8_t)(x * 7 + 3);
    sum16(buf + 128 + shift, IN[0], IN[1], IN[2], IN[3], IN[4], IN[5], IN[6], IN[7], IN[8], IN[9], IN[10], IN[11], IN[12], IN[13], IN[14], buf + 128, N);
    sum(buf, sizeof buf);
  }
  static uint16_t d[N];
  // every 16-bit value
  for (int base = 0; base < 65536; base += N) {
    for (int x = 0; x < N; x++) U[x] = (uint16_t)(base + x), S[x] = (int16_t)(base + x);
    u9(d, U, N), sum(d, sizeof d);
    u121(d, U, N), sum(d, sizeof d);
    u641(d, U, N), sum(d, sizeof d);
    u7u(d, U, N), sum(d, sizeof d);
    b25(d, IN[0], N), sum(d, sizeof d);
    s9(d, S, N), sum(d, sizeof d);
    s121(d, S, N), sum(d, sizeof d);
  }
  printf("%08x\n", h);
  return 0;
}
