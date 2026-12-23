#include <stdio.h>
#include <limits.h>
struct P { int a; double b; };
typedef struct { long hi, lo; } W;
#pragma omp declare reduction(sum : struct P : omp_out.a += omp_in.a, omp_out.b += omp_in.b)
#pragma omp declare reduction(+ : W : omp_out.hi += omp_in.hi, omp_out.lo += omp_in.lo) initializer(omp_priv = { 0, 0 })
static void lo(int *p) { *p = INT_MAX; }
#pragma omp declare reduction(least : int : omp_out = omp_in < omp_out ? omp_in : omp_out) \
    initializer(lo(&omp_priv))
#pragma omp declare reduction(least : double, float : omp_out = omp_in < omp_out ? omp_in : omp_out) initializer(omp_priv = 1e30)
#pragma omp declare reduction(keep : long : omp_out += omp_in - 10) initializer(omp_priv = omp_orig)
int main(void) {
  struct P p = { 1, 2.5 };
  W w[2] = { { 0, 1 }, { 2, 3 } };
  int m = 1000; double d = 5; float f = 7;
#pragma omp parallel for reduction(sum : p) reduction(+ : w) reduction(least : m, d, f)
  for (int i = 0; i < 100; i++) {
    p.a += i; p.b += 0.5; w[i & 1].hi++; w[i & 1].lo += i;
    if (i * 7 % 50 < m) m = i * 7 % 50;
    if (i == 60) { d = -1.5; f = 3; }
  }
  long k = 10;
#pragma omp parallel num_threads(4) reduction(keep : k)
  {
    k += 1;
#pragma omp barrier
  }
  printf("%d %g %ld %ld %ld %ld %d %g %g %ld\n", p.a, p.b, w[0].hi, w[0].lo, w[1].hi, w[1].lo, m, d, (double)f, k);
  int tk = 0;
#pragma omp parallel num_threads(3)
#pragma omp sections reduction(+ : tk) 
  {
#pragma omp section
    tk += 2;
#pragma omp section
    tk += 5;
  }
  printf("%d\n", tk);
  return 0;
}
