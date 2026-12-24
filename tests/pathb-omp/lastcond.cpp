// lastprivate(conditional: x): the value of the last iteration that writes x, in any schedule; x stays when none does
#include <cstdio>
short g = 7;
struct S {
  int m; double &r;
  void f(short &x, int n) {
#pragma omp parallel for lastprivate(conditional: x, m, r) schedule(dynamic, 3) num_threads(4)
    for (int i = 0; i < n; i++) {
      if (i % 17 == 4) x = i;
      if (i % 19 == 2) m = i + 1;
      if (i % 23 == 5) r += i;      // a private copy: only that it is written counts
      if (i % 23 == 5) r = i / 2.0;
    }
  }
};
int main()
{
  int a = -1, b = -2, c = -3, d = -4, e = -5, z = 40, never = 5, t[4] = {0, 0, 0, 0}, *p = nullptr;
  long k = -6;
  double r = 0;
  short x = 0;
  S s{0, r};
  s.f(x, 200);
  printf("%d %d %g\n", x, s.m, r);
#pragma omp parallel num_threads(4)
  {
#pragma omp for lastprivate(conditional: a, p, never) schedule(static, 1) nowait
    for (int i = 0; i < 100; i++) { if (i * 7 % 50 == 1) a = i; if (i == 70) p = &t[2]; if (i > 200) never = i; }
#pragma omp for collapse(2) lastprivate(conditional: b) schedule(guided)
    for (int i = 9; i > 0; i--) for (int j = 0; j < 9; j++) if ((i + j) % 7 == 3) b = i * 100 + j;
#pragma omp for collapse(2) lastprivate(conditional: c)      // the inner bounds depend on i
    for (int i = 0; i < 12; i++) for (int j = 0; j < i; j++) if (j == 4) c = i * 100 + j;
#pragma omp for firstprivate(z) lastprivate(conditional: z) schedule(static, 2)      // z = z is a write too
    for (int i = 0; i < 64; i++) if (i == 3) z = 41; else if (i == 60) z = z;
#pragma omp for simd lastprivate(conditional: k)
    for (int i = 0; i < 50; i++) if (i % 9 == 0) k = i;
#pragma omp sections lastprivate(conditional: g)
    {
      g = 1;
#pragma omp section
      if (t[0] == 0) g = 2;
#pragma omp section
      if (t[1] == 1) g = 3;
    }
  }
#pragma omp simd lastprivate(conditional: d)
  for (int i = 0; i < 30; i++) if (i % 11 == 3) d = i;
#pragma omp simd collapse(2) lastprivate(conditional: e)
  for (int i = 0; i < 5; i++) for (int j = 0; j < 5; j++) if (i * j == 6) e = i * 10 + j;
  volatile int vol = -7;
#pragma omp parallel for lastprivate(conditional: vol) schedule(dynamic) num_threads(4)
  for (int i = 0; i < 90; i++) if (i % 13 == 6) vol = i;
  printf("%d\n", vol);
  int sum = 0, big = -1, w = -1, pre[64];
#pragma omp parallel for reduction(inscan, +: sum) lastprivate(conditional: big, w) num_threads(4)
  for (int i = 0; i < 64; i++) {
    { sum += i; if (i < 40) w = i; }
#pragma omp scan inclusive(sum)
    { pre[i] = sum; if (sum < 1000) big = sum; if (i == 39 || i == 5) w = -i; }
  }
  printf("%d %d %d %d %d %d %d %ld %d %d %d %d %d\n", a, b, c, d, e, z, never, k, g, (int)(p - t), pre[63], big, w);
}
