/* reductions, atomics and data sharing of GCC's integer _Complex types */
#include <stdio.h>
typedef _Complex int ci; typedef _Complex unsigned char cuc; typedef _Complex long cl;
#define P(v) printf(#v " %lld %lld\n", (long long)__real__ (v), (long long)__imag__ (v))
int main(void) {
  ci s = 1, m = 1 + 1i, a[4] = {0}, f = 3 - 2i, last = 0, *p = a; cuc c = 250 + 3i; cl d = 5000000000 + 1i, t = 0; int all = 1, k = 3; ci v[k];
  for (int i = 0; i < k; i++) v[i] = i;
#pragma omp parallel for num_threads(4) reduction(+ : s, c, d, a[1:2], v) reduction(* : m) reduction(- : t) reduction(&& : all) firstprivate(f) lastprivate(last)
  for (int i = 0; i < 24; i++) {
    s += i + 2i; c += 3 + 1i; d += (cl)i * 1000000000 * 1i; a[1 + i % 2] += f; v[i % 3] += i * 1i; if (i % 8 == 0) m *= 2 - 1i; t -= i + 1i; all = all && f; last = i - f;
  }
  P(s); P(m); P(c); P(d); P(a[0]); P(a[1]); P(a[2]); P(v[0]); P(v[1]); P(v[2]); P(t); P(last); printf("%d\n", all);
  s = 0;
#pragma omp parallel num_threads(4)
#pragma omp single
#pragma omp taskloop reduction(+ : s)
  for (int i = 0; i < 20; i++) s += (i + 1i) * (1 - 1i);
  P(s);
  s = 0;
#pragma omp parallel for num_threads(4)
  for (int i = 0; i < 100; i++) {
#pragma omp critical
    s += 1i * i;
  }
  P(s); (void)p;
  return 0;
}
