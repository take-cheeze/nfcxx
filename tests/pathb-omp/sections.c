#include <stdio.h>
#include <stdlib.h>
typedef struct { int a; double b; } G;
#pragma omp declare reduction(jn : G : omp_out.a += omp_in.a, omp_out.b += omp_in.b)
int gl[10]; static double *gp;
void f(int n, int *p, int (*m)[4], G *g, double a[], int lo) {
  int i, vla[n];
  for (i = 0; i < n; i++) vla[i] = i;
#pragma omp parallel for reduction(+ : p[0:n], a[lo:3]) reduction(max : vla[1:n - 2]) reduction(jn : g[:2]) reduction(+ : m[1:2][0:4], gl[2:5]) reduction(- : gp[0:2])
  for (i = 0; i < 100; i++) { p[i % n] += i; a[lo + i % 3] += 0.5; if (i % n > 0 && i % n < n - 1) vla[i % n] = i; g[i & 1].a++; g[i & 1].b += i; m[1 + (i & 1)][i % 4] += i; gl[2 + i % 5]++; gp[i & 1] -= 1; }
  for (i = 0; i < n; i++) printf("%d %d ", p[i], vla[i]);
  printf("\n%g %g %g %d %g %d %g\n", a[lo], a[lo + 1], a[lo + 2], g[0].a, g[0].b, g[1].a, g[1].b);
}
int main(void) {
  int p[7] = { 1, 2, 3 }, m[3][4] = { { 0 } }, i, j, e[5] = { 0 }, s = 0; double a[6] = { 0 }; G g[2] = { { 1, 2 }, { 3, 4 } };
  gp = calloc(2, sizeof *gp);
  f(7, p, m, g, a, 2);
  for (i = 0; i < 3; i++) for (j = 0; j < 4; j++) printf("%d ", m[i][j]);
  for (i = 0; i < 10; i++) printf("%d ", gl[i]);
  printf("%g %g\n", gp[0], gp[1]);
#pragma omp parallel num_threads(3) reduction(+ : e[1:3])
  { e[1]++; e[3] += 2;
#pragma omp for reduction(+ : s)
    for (i = 0; i < 10; i++) { e[2] += i; s += i; } }
  printf("%d %d %d %d %d %d\n", e[0], e[1], e[2], e[3], e[4], s);
#pragma omp parallel
#pragma omp single
#pragma omp taskgroup task_reduction(+ : e[0:5])
  for (i = 0; i < 20; i++)
#pragma omp task in_reduction(+ : e[0:5]) firstprivate(i)
    e[i % 5] += i;
  printf("%d %d %d %d %d\n", e[0], e[1], e[2], e[3], e[4]);
#pragma omp parallel for simd reduction(+ : e[:])
  for (i = 0; i < 20; i++) e[i % 5]++;
#pragma omp parallel
#pragma omp single
#pragma omp taskloop reduction(+ : e[1:4])
  for (i = 0; i < 20; i++) e[1 + i % 4]++;
#pragma omp teams distribute parallel for reduction(+ : e[1:4])
  for (i = 0; i < 20; i++) e[1 + i % 4]++;
  printf("%d %d %d %d %d %d\n", e[0], e[1], e[2], e[3], e[4], p[2]);
  return 0;
}
