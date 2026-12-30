// Products and signed shifts of 64-bit lanes (tools/pathb-cg -Y, -Yq). The instruction for a product is chosen by what the factors
// can be: each loop here has factors that would give another result with a wrong choice. tests/vectorize/wide.sh.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define N 1003
static int32_t A[N], B[N];
static uint32_t UA[N], VA[N];
static int16_t H[N];
static int64_t P[N], Q[N], o[N];

#define ARRAYS const int32_t *a, const int32_t *b, const uint32_t *u, const uint32_t *v, const int16_t *h, const int64_t *p, const int64_t *q
#define LOOP(name, expr) \
  __attribute__((noinline)) static void name(int64_t *restrict d, ARRAYS, int n) { \
    for (int i = 0; i < n; i++) d[i] = (expr); \
  }
typedef uint64_t U;
// 32-bit numbers with a sign, without, and one of each
LOOP(ss, (int64_t)a[i] * b[i])
LOOP(uu, (int64_t)((U)u[i] * v[i]))
LOOP(su, (int64_t)((U)(int64_t)a[i] * (U)v[i]))
LOOP(sh, (int64_t)h[i] * a[i])
// constants: a signed one, one of more than 32 bits, one that needs its own high half
LOOP(sk, (int64_t)a[i] * -3808428)
LOOP(big, (int64_t)a[i] * 950314461429ll)
LOOP(uk, (int64_t)((U)u[i] * 0xfffffff5u))
// any 64 bits
LOOP(ll, (int64_t)((U)p[i] * (U)q[i]))
LOOP(ls, (int64_t)((U)p[i] * (U)(int64_t)a[i]))
// values that left 32 bits on the way: a sum, a shifted square, a sum that wraps
LOOP(sum, ((int64_t)a[i] + b[i]) * a[i])
LOOP(square, ((((int64_t)a[i] * a[i] + 134217728) >> 28) * -369098) + (int64_t)a[i] * -3808428)
LOOP(wraps, (int64_t)(((U)p[i] + (U)q[i]) * (U)u[i]))
LOOP(wrap32, (int64_t)((U)((int64_t)a[i] * a[i]) * (U)((int64_t)b[i] * b[i])) * 3)
// shifts with a sign: of negative numbers, by 0, 1, 32 and 63
LOOP(s0, (p[i] + 0) >> 0)
LOOP(s1, p[i] >> 1)
LOOP(s32, p[i] >> 32)
LOOP(s63, p[i] >> 63)
LOOP(sprod, ((int64_t)a[i] * b[i]) >> 7)
LOOP(uprod, (int64_t)((U)u[i] * v[i]) >> 7)
LOOP(narrow, (int32_t)(((int64_t)(a[i] + b[i]) * 950314461429ll + 2147483648ll) >> 32))
// a signed shift that is cut to 32 bits and extended again: the lane as it is where the shift leaves 32 bits, else not
LOOP(back32, (int64_t)(int32_t)(p[i] >> 32) * b[i])
LOOP(back16, (int64_t)(int32_t)(p[i] >> 16) * b[i])
LOOP(uback, (int64_t)(uint32_t)(p[i] >> 32))
LOOP(twice, (int64_t)(int32_t)((uint32_t)(p[i] >> 32) + 1u))
// one that is only read for its low 32 bits (a shift without a sign gives them up to 32 places), and ones read for more
LOOP(low8, (int32_t)((uint32_t)(p[i] >> 8) + 540u))
LOOP(low32, (int32_t)((uint32_t)(p[i] >> 32) + 540u))
LOOP(low33, (int32_t)((uint32_t)(p[i] >> 33) + 540u))
LOOP(both, (p[i] >> 20) + (int32_t)((uint32_t)(p[i] >> 20) + 1u))
__attribute__((noinline)) static int64_t dot(const int32_t *a, const int32_t *b, int n) {
  U s = 0;
  for (int i = 0; i < n; i++) s += (U)(((int64_t)a[i] * b[i]) >> 3);
  return (int64_t)s;
}

static U seed = 0x9e3779b97f4a7c15u;
static U rnd(void) {
  seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17;
  return seed;
}
static U fold(U s, U x) { return (s ^ x) * 1099511628211u; }

int main(void) {
  static const int64_t edge[] = {0, 1, -1, 2147483647, -2147483647 - 1, 2147483648ll, 4294967295ll, 4294967296ll, -4294967296ll,
                                 INT64_MAX, INT64_MIN, 0x7fffffff80000000ll};
  const int ne = (int)(sizeof edge / sizeof *edge);
  U s = 1469598103934665603u;
  for (int r = 0; r < 4; r++) {
    for (int i = 0; i < N; i++) {
      const int e = i < ne * ne;
      P[i] = e ? edge[i % ne] : (int64_t)rnd();
      Q[i] = e ? edge[i / ne] : (int64_t)rnd();
      A[i] = (int32_t)(uint32_t)P[i], B[i] = (int32_t)(uint32_t)Q[i];
      UA[i] = (uint32_t)P[i], VA[i] = (uint32_t)Q[i];
      H[i] = (int16_t)P[i];
    }
#define RUN(f) memset(o, 0, sizeof o), f(o, A, B, UA, VA, H, P, Q, N - r); for (int i = 0; i < N; i++) s = fold(s, (U)o[i]);
    RUN(ss) RUN(uu) RUN(su) RUN(sh) RUN(sk) RUN(big) RUN(uk) RUN(ll) RUN(ls) RUN(sum) RUN(square) RUN(wraps) RUN(wrap32)
    RUN(s0) RUN(s1) RUN(s32) RUN(s63) RUN(sprod) RUN(uprod) RUN(narrow)
    RUN(back32) RUN(back16) RUN(uback) RUN(twice) RUN(low8) RUN(low32) RUN(low33) RUN(both)
    s = fold(s, (U)dot(A, B, N - r));
  }
  printf("%016llx\n", (unsigned long long)s);
  return 0;
}
