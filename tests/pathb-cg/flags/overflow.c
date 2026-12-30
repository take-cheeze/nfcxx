#include <stdio.h>
#include <stdint.h>
#include <limits.h>
int addo(long, long, long *), addn(long, long, long *), subo(long, long, long *), addw(int, int, int *), subw(int, int, int *);
int addk(long, long *), subk(long, long *);
int between(long, long, long *), twice(long, long, long *), third(long, long, long), carry(unsigned long, unsigned long, long *);
int wrongsub(long, long, long *), other(long, long, long *);
static const long L[] = {0, 1, -1, 2, -2, 49151, 49152, 49153, -49152, LONG_MAX, LONG_MIN, LONG_MAX - 1, LONG_MIN + 1, LONG_MIN + 49151, LONG_MIN + 49152,
                         1L << 62, (1L << 62) - 1, -(1L << 62), -(1L << 62) - 1, INT_MAX, INT_MIN, 0x7fffffffL + 1};
static const int W[] = {0, 1, -1, INT_MAX, INT_MIN, INT_MAX - 1, INT_MIN + 1, 1 << 30, -(1 << 30), 12345};
#define N(a) (int)(sizeof(a) / sizeof *(a))
#define CHECK(name, got, want, r, wr) \
  do { if ((got) != (want) || (!(want) && (r) != (wr))) { printf("FAIL %s %d\n", name, n); bad = 1; } n++; } while (0)
int main(void) {
  int bad = 0, n = 0;
  for (int i = 0; i < N(L); i++) {
    long a = L[i], r, w, x;
    int o;
    r = 77, o = __builtin_add_overflow(a, 1L << 62, &w); CHECK("addk", addk(a, &r), o, r, w);
    r = 77, o = __builtin_sub_overflow(a, 49152L, &w); CHECK("subk", subk(a, &r), o, r, w);
    for (int j = 0; j < N(L); j++) {
      long b = L[j];
      r = 77, o = __builtin_add_overflow(a, b, &w); CHECK("addo", addo(a, b, &r), o, r, w);
      r = 77; CHECK("addn", addn(a, b, &r), o, r, w);
      r = 77; CHECK("between", between(a, b, &r), o, r, w);
      r = 77; if (twice(a, b, &r) != o || r != (o ? (long)((unsigned long)a ^ ((unsigned long)a + (unsigned long)b)) : w)) printf("FAIL twice\n"), bad = 1;
      x = (long)((unsigned long)a + (unsigned long)b);
      if (third(a, b, 5) != (((a ^ x) & (5 ^ x)) < 0)) printf("FAIL third\n"), bad = 1;
      if (carry((unsigned long)a, (unsigned long)b, &r) != ((unsigned long)x < (unsigned long)a)) printf("FAIL carry\n"), bad = 1;
      if (other(a, b, &r) != (((a ^ x) & (b ^ x)) > 0)) printf("FAIL other\n"), bad = 1;
      r = 77, o = __builtin_sub_overflow(a, b, &w); CHECK("subo", subo(a, b, &r), o, r, w);
      x = (long)((unsigned long)a - (unsigned long)b);
      if (wrongsub(a, b, &r) != (((b ^ x) & (a ^ b)) < 0)) printf("FAIL wrongsub\n"), bad = 1;
    }
  }
  for (int i = 0; i < N(W); i++)
    for (int j = 0; j < N(W); j++) {
      int a = W[i], b = W[j], r = 77, w, o = __builtin_add_overflow(a, b, &w);
      CHECK("addw", addw(a, b, &r), o, r, w);
      r = 77, o = __builtin_sub_overflow(a, b, &w); CHECK("subw", subw(a, b, &r), o, r, w);
    }
  if (!bad) printf("ok values\n");
  return bad;
}
