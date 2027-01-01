// Bytes read or written at every second, third or fourth place, as rgb24, rgba and halved chroma planes have them (tools/pathb-cg/vec.cpp:
// pshufb), loops over very many arrays, and fmin / fmax of a quotient. Every count of pixels, the arrays against pages that
// may not be touched, arrays that overlap, and cases that must stay as written. A sum is printed: that of gcc's scalar loops.
// tests/vectorize/stride.sh.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define NI __attribute__((noinline))
#define N 137

// the three colours of rgb24, to planes of floats and back
NI static void split3(float *restrict r, float *restrict g, float *restrict b, const uint8_t *s, int n) {
  for (int x = 0; x < n; x++) r[x] = (float)(int)s[3 * x], g[x] = (float)(int)s[3 * x + 1], b[x] = (float)(int)s[3 * x + 2];
}
NI static void swap3(uint8_t *restrict d, const uint8_t *restrict s, int n) {
  for (int x = 0; x < n; x++) d[3 * x + 0] = s[3 * x + 2], d[3 * x + 1] = s[3 * x + 1], d[3 * x + 2] = (uint8_t)(255 - s[3 * x]);
}
NI static void join3(uint8_t *restrict d, const uint8_t *restrict a, const uint8_t *restrict b, const uint8_t *restrict c, int n) {
  for (int x = 0; x < n; x++) d[3 * x] = (uint8_t)(a[x] + 1), d[3 * x + 1] = b[x], d[3 * x + 2] = (uint8_t)(c[x] ^ 90);
}
NI static void join2(uint8_t *restrict d, const uint8_t *restrict a, const uint8_t *restrict b, int n) {
  for (int x = 0; x < n; x++) d[2 * x + 1] = a[x], d[2 * x] = b[x];
}
// one of the three, one of the two, two of the three: what is read ends at the last byte that is used
NI static void one3(uint8_t *restrict d, const uint8_t *restrict s, int n) {
  for (int x = 0; x < n; x++) d[x] = s[3 * x];
}
NI static void one2(uint8_t *restrict d, const uint8_t *restrict s, int n) {
  for (int x = 0; x < n; x++) d[x] = s[2 * x];
}
NI static void two3(uint8_t *restrict d, const uint8_t *restrict s, int n) {
  for (int x = 0; x < n; x++) d[x] = (uint8_t)(s[3 * x] - s[3 * x + 2]);
}
NI static void signed3(int32_t *restrict d, const int8_t *restrict s, int n) {
  for (int x = 0; x < n; x++) d[x] = s[3 * x] * 3 + s[3 * x + 1] * 5 + s[3 * x + 2] * 7;
}
// words: 8 pixels a step
NI static void words3(uint8_t *restrict d, const uint8_t *restrict s, const uint16_t *restrict k, int n) {
  for (int x = 0; x < n; x++) {
    d[3 * x] = (uint8_t)((s[3 * x] * k[x]) >> 8);
    d[3 * x + 1] = (uint8_t)((s[3 * x + 1] * k[x]) >> 8);
    d[3 * x + 2] = (uint8_t)((s[3 * x + 2] * k[x]) >> 8);
  }
}
// rgba: the four apart, together again, some of them
NI static void split4(float *restrict r, float *restrict g, float *restrict b, const uint8_t *s, int n) {
  for (int x = 0; x < n; x++) r[x] = (float)(int)s[4 * x], g[x] = (float)(int)s[4 * x + 1], b[x] = (float)(int)(s[4 * x + 2] + s[4 * x + 3]);
}
NI static void join4(uint8_t *restrict d, const uint8_t *restrict s, const uint8_t *restrict a, int n) {
  for (int x = 0; x < n; x++) d[4 * x] = s[4 * x + 2], d[4 * x + 1] = (uint8_t)(a[x] + s[4 * x + 1]), d[4 * x + 2] = s[4 * x], d[4 * x + 3] = s[4 * x + 3];
}
NI static void one4(uint8_t *restrict d, const uint8_t *restrict s, int n) {
  for (int x = 0; x < n; x++) d[x] = s[4 * x];
}
NI static void two4(uint8_t *restrict d, const uint8_t *restrict s, int n) {
  for (int x = 0; x < n; x++) d[x] = (uint8_t)(s[4 * x + 3] - s[4 * x + 1]);
}
NI static void over4(uint8_t *d, const uint8_t *s, int n) {
  for (int x = 0; x < n; x++) d[4 * x] = s[4 * x + 3], d[4 * x + 1] = s[4 * x + 2], d[4 * x + 2] = s[4 * x + 1], d[4 * x + 3] = s[4 * x];
}
NI static void holes4(uint8_t *restrict d, const uint8_t *restrict s, int n) {
  for (int x = 0; x < n; x++) d[4 * x] = s[x], d[4 * x + 1] = s[x], d[4 * x + 3] = s[x];
}
// in place, and in arrays that may be one another: the loop has to see it
NI static void place3(uint8_t *d, int n) {
  for (int x = 0; x < n; x++) d[3 * x] = d[3 * x + 1], d[3 * x + 1] = d[3 * x + 2], d[3 * x + 2] = (uint8_t)(d[3 * x] + 1);
}
NI static void over3(uint8_t *d, const uint8_t *s, int n) {
  for (int x = 0; x < n; x++) d[3 * x] = s[3 * x + 2], d[3 * x + 1] = s[3 * x + 1], d[3 * x + 2] = s[3 * x];
}
// what is between is not written (these stay as written)
NI static void holes3(uint8_t *restrict d, const uint8_t *restrict s, int n) {
  for (int x = 0; x < n; x++) d[3 * x] = s[x], d[3 * x + 2] = s[x];
}
// a store between the reads of one memory
NI static void between(uint8_t *d, int n) {
  for (int x = 0; x < n; x++) {
    const uint8_t a = d[3 * x];
    d[3 * x + 1] = a;
    d[3 * x + 2] = (uint8_t)(d[3 * x + 1] + a);
  }
}

// fmin and fmax of quotients: by what is never 0, and by what is, where 0 / 0 is a NaN that fmin passes over
NI static void quot(float *restrict d, const uint8_t *restrict s, int n) {
  for (int x = 0; x < n; x++) d[x] = fminf(fmaxf((float)(int)s[x] / 255.0f, (float)(int)s[x + 1] / -7.0f), 0.75f);
}
NI static void quot0(float *restrict d, const uint8_t *restrict s, int n) {
  for (int x = 0; x < n; x++) d[x] = fminf(0.5f, fmaxf((float)(int)s[x] / (float)(int)(s[x + 1] & 3), 0.25f)) + fmaxf(fminf(2.0f, (float)(int)(s[x] & 1) / (float)(int)(s[x + 1] & 1)), -1.0f);
}

// 64 arrays in one loop
#define L4(m, p) m(p##0) m(p##1) m(p##2) m(p##3)
#define L16(m, p) L4(m, p##0) L4(m, p##1) L4(m, p##2) L4(m, p##3)
#define L64(m) L16(m, a) L16(m, b) L16(m, c) L16(m, e)
#define PARAM(p) , const uint8_t *p
#define ADD(p) +p[x]
NI static void sum64(uint8_t *d, int n L64(PARAM)) {
  for (int x = 0; x < n; x++) d[x] = (uint8_t)((0 L64(ADD)) >> 3);
}

// read from the last to the first, in lanes of 1 and 2 bytes (vec.cpp: turn)
NI static void back1(uint8_t *d, const uint8_t *s, int n) {
  for (int x = 0; x < n; x++) d[x] = s[n - 1 - x];
}
NI static void back2(uint16_t *d, const uint16_t *s, int n) {
  for (int x = 0; x < n; x++) d[x] = (uint16_t)(s[n - 1 - x] + 259);
}
NI static void backmix(uint16_t *restrict d, const uint8_t *restrict s, const uint8_t *restrict t, int n) {
  for (int x = 0; x < n; x++) d[x] = (uint16_t)(s[n - 1 - x] * 3 + t[x]);
}
NI static void back3(uint8_t *restrict d, const uint8_t *restrict a, const uint8_t *restrict b, const uint8_t *restrict c, int n) {
  for (int x = 0; x < n; x++) d[3 * x] = a[n - 1 - x], d[3 * x + 1] = b[n - 1 - x], d[3 * x + 2] = c[n - 1 - x];
}

// too few for 32 bytes, so vectors of 16
NI static void back31(uint8_t *restrict d, const uint8_t *restrict s) {
  for (int x = 0; x < 31; x++) d[x] = s[30 - x];
}
NI static void back15(uint16_t *restrict d, const uint16_t *restrict s) {
  for (int x = 0; x < 15; x++) d[x] = s[14 - x];
}

static uint32_t h = 2166136261u;
static void sum(const void *p, size_t n) {
  for (const uint8_t *q = p; n--; q++) h = (h ^ *q) * 16777619u;
}

// A long loop whose values come before their uses (tools/pathb-cg/opt.cpp, late_values): the loads are made where their
// values are used, but not beyond the store to what one of them read
#define T(k) + s[x + k] * s[x + (k) + 1]
NI static void late(uint8_t *restrict d, uint16_t *restrict a, const uint8_t *restrict s, int n) {
  for (int x = 0; x < n; x++) {
    const uint16_t old = a[x];
    const uint16_t t = (uint16_t)(0 T(0) T(1) T(2) T(3) T(4) T(5) T(6) T(7) T(8) T(9) T(10) T(11) T(12) T(13) T(14) T(15) T(16) T(17));
    a[x] = t;
    d[x] = (uint8_t)(old + (t >> 8));
  }
}
#undef T

int main(void) {
  const size_t page = (size_t)sysconf(_SC_PAGESIZE);
  // two pages that can be touched, with one on each side that cannot
  uint8_t *m[2];
  for (int k = 0; k < 2; k++) {
    uint8_t *p = mmap(0, 4 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED || mprotect(p, page, PROT_NONE) || mprotect(p + 3 * page, page, PROT_NONE)) return 1;
    m[k] = p + page;
  }
  uint8_t *const in = m[0], *const out = m[1], *const iend = in + 2 * page, *const oend = out + 2 * page;
  uint32_t r = 1;
  for (size_t i = 0; i < 2 * page; i++) r = r * 1103515245u + 12345u, in[i] = (uint8_t)(r >> 16);
  static float f[3][N];
  static int32_t w[N];
  static uint16_t k16[N];
  static uint8_t b[3 * N + 512], c[3 * N + 512];
  for (int x = 0; x < N; x++) k16[x] = (uint16_t)(x * 2 + 7);
  for (int n = 0; n <= N; n++) {
    for (int at = 0; at < 2; at++) {   // the arrays end at the end of the pages, or begin at their beginning
      const uint8_t *s3 = at ? in : iend - 3 * n, *s2 = at ? in : iend - 2 * n, *s1 = at ? in : iend - n;
      // (those of which one byte of a step is read end with that byte)
      const uint8_t *e3 = at ? in : iend - (n ? 3 * n - 2 : 0), *e2 = at ? in : iend - (n ? 2 * n - 1 : 0);
      uint8_t *d3 = at ? out : oend - 3 * n, *d2 = at ? out : oend - 2 * n, *d1 = at ? out : oend - n;
      memset(out, 0x55, 2 * page), memset(f, 0, sizeof f), memset(w, 0, sizeof w);
      split3(f[0], f[1], f[2], s3, n), sum(f, sizeof f);
      swap3(d3, s3, n), sum(out, 2 * page);
      join3(d3, s1, s1, s1, n), sum(out, 2 * page);
      join2(d2, s1, s1, n), sum(out, 2 * page);
      one3(d1, e3, n), sum(out, 2 * page);
      one2(d1, e2, n), sum(out, 2 * page);
      two3(d1, s3, n), sum(out, 2 * page);
      signed3(w, (const int8_t *)s3, n), sum(w, sizeof w);
      words3(d3, s3, k16, n), sum(out, 2 * page);
      holes3(d3, s1, n), sum(out, 2 * page);
      back1(d1, s1, n), sum(out, 2 * page);
      back2((uint16_t *)d2, (const uint16_t *)s2, n), sum(out, 2 * page);
      backmix((uint16_t *)d2, s1, s1, n), sum(out, 2 * page);
      back3(d3, s1, s1, s1, n), sum(out, 2 * page);
      back31(at ? out : oend - 31, at ? in : iend - 31), sum(out, 2 * page);
      back15((uint16_t *)(at ? out : oend - 30), (const uint16_t *)(at ? in : iend - 30)), sum(out, 2 * page);
      {
        const uint8_t *s4 = at ? in : iend - 4 * n, *e4 = at ? in : iend - (n ? 4 * n - 3 : 0);
        uint8_t *d4 = at ? out : oend - 4 * n;
        memset(f, 0, sizeof f);
        split4(f[0], f[1], f[2], s4, n), sum(f, sizeof f);
        join4(d4, s4, s1, n), sum(out, 2 * page);
        one4(d1, e4, n), sum(out, 2 * page);
        two4(d1, s4, n), sum(out, 2 * page);
        holes4(d4, s1, n), sum(out, 2 * page);
      }
    }
    for (int x = 0; x < 3 * N + 512; x++) b[x] = (uint8_t)(x * 7 + 3);
    place3(b, n), between(b, n), sum(b, sizeof b);
  }
  for (int shift = -100; shift <= 100; shift += 1) {
    for (int x = 0; x < 3 * N + 512; x++) b[x] = (uint8_t)(x * 11 + 5);
    over3(b + 128 + shift, b + 128, N), sum(b, sizeof b);
    over4(b + 128 + shift, b + 128, 3 * N / 4), sum(b, sizeof b);
    // written where it is read, from the other end: the steps of a vector would see what they wrote
    back1(b + 128 + shift, b + 128, N), sum(b, sizeof b);
    back2((uint16_t *)(b + 128) + shift / 2, (const uint16_t *)(b + 128), N / 2), sum(b, sizeof b);
  }
  static float q[1000];
  for (int n = 990; n <= 1000; n++) {
    memset(q, 0, sizeof q), quot(q, in, n), sum(q, sizeof q);
    memset(q, 0, sizeof q), quot0(q, in, n), sum(q, sizeof q);
  }
#define ARG(p) , in + 3 * (__COUNTER__ - base)
  for (int shift = -40; shift <= 40; shift += 8) {
    static uint8_t d[1200];
    enum { base = __COUNTER__ + 1 };
    sum64(d, 1000 L64(ARG)), sum(d, sizeof d);
    uint8_t *o = in + 100 + shift;   // over some of what is read
    uint8_t keep[1100];
    memcpy(keep, o, sizeof keep);
    enum { again = __COUNTER__ + 1 };
#undef ARG
#define ARG(p) , in + 3 * (__COUNTER__ - again)
    sum64(o, 1000 L64(ARG)), sum(o, 1000);
    memcpy(o, keep, sizeof keep);
#undef ARG
#define ARG(p) , in + 3 * (__COUNTER__ - base)
  }
  for (int n = 0; n <= 70; n++) {
    static uint8_t d[96];
    static uint16_t a[96];
    for (int x = 0; x < 96; x++) a[x] = (uint16_t)(x * 2311 + n);
    memset(d, 0, sizeof d), late(d, a, in, n), sum(d, sizeof d), sum(a, sizeof a);
  }
  printf("%08x\n", h);
  return 0;
}
