/* GCC's nested functions around, in and between constructs. */
#include <stdio.h>
#include <omp.h>
static int ap(int (*f)(int), int x) { return f(x); }
int main(void) {
  int n = 3, r = 0, q = 0;
#pragma omp parallel sections firstprivate(n) reduction(+:r)
  {
    #pragma omp section
    { int k = 5; int g(int x) { return x * n + k; } r += g(2) + ap(g, 3); }
    #pragma omp section
    { int h(int x) { return n - x; } r += h(2); r += ap(h, 4); }
  }
  int a[4][5];
#pragma omp parallel for collapse(2) reduction(+:q)
  for (int i = 0; i < 4; i++) for (int j = 0; j < 5; j++) { int g(int x) { return x + i * 10 + j; } a[i][j] = ap(g, 1); q += g(0); }
  int s = 0, t = 0; void add(int v) {
#pragma omp atomic
    s += v;
  }
#pragma omp parallel num_threads(3)
  { int me = omp_get_thread_num(); int mine(void) { return me * me; }
#pragma omp for
    for (int i = 0; i < 100; i++) add(i);
#pragma omp critical
    t += mine();
#pragma omp single
    { 
#pragma omp task
      add(1000);
#pragma omp task firstprivate(me)
      { int w(void) { return me + 1; } if (w() == omp_get_num_threads() + 100) add(7); }
#pragma omp taskloop
      for (int i = 0; i < 10; i++) add(i);
    }
  }
  double d = 0; void sum(int m) {
#pragma omp parallel for reduction(+:d) schedule(static, 2)
    for (int i = 0; i < m; i++) d += i * n;
  }
  sum(20);
#pragma omp simd
  for (int i = 0; i < 5; i++) { int g(int x) { return x + i; } a[0][i] += g(1); }
#pragma omp target map(tofrom: s)
  { int z(int x) { return x + s; } s = z(4); }
  for (int i = 0; i < 20; i++) printf("%d ", a[i / 5][i % 5]);
  printf("%d %d %d %d %g\n", r, q, s, t, d); return 0; }
