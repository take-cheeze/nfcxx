extern long sumsq(long x, long n);
#include <stdio.h>
static long ref(long x, long n) { long s = 0; for (long i = 0; i < n; i++) s += x + i * i; return s; }
int main(void) {
  int bad = 0;
  for (long n = -3; n <= 40; n++)
    if (sumsq(7, n) != ref(7, n)) { printf("n=%ld got %ld want %ld\n", n, sumsq(7, n), ref(7, n)); bad = 1; }
  if (!bad) printf("mixcls ok\n");
  return bad;
}
