#include <omp.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
int main(void) {
  int i, j, a[200], last = -1, f = 3, n = 200, tasks = 0, priv = 7;
  long s = 0, p = 1, t = 0;
  memset(a, 0, sizeof a);
#pragma omp parallel num_threads(4)
#pragma omp single
  {
#pragma omp taskloop
    for (i = 0; i < n; i++) a[i]++;
#pragma omp taskloop grainsize(7) firstprivate(f) lastprivate(last)
    for (i = 0; i < n; i += 3) { a[i] += f; f = 3; last = i; }
#pragma omp taskloop num_tasks(5) reduction(+: s) reduction(*: p) private(priv)
    for (i = 1; i <= 100; i++) { priv = i; s += priv; if (i < 6) p *= i; }
#pragma omp taskloop collapse(2) nogroup shared(t)
    for (i = 0; i < 10; i++) for (j = 9; j >= 0; j--)
#pragma omp atomic
      t += i * j;
#pragma omp taskwait
#pragma omp taskloop grainsize(strict: 10) if(0)
    for (i = 0; i < 95; i++) if (i % 10 == 0) tasks++;
#pragma omp taskloop simd num_tasks(strict: 4)
    for (i = 0; i < n; i++) a[i] += 100;
#pragma omp taskgroup task_reduction(+: s)
    for (int k = 0; k < 10; k++)
#pragma omp task in_reduction(+: s)
      s += k;
  }
#pragma omp parallel master taskloop reduction(+: t) num_threads(3)
  for (i = 0; i < 100; i++) t += i;
#pragma omp parallel masked taskloop simd lastprivate(i)
  for (i = 0; i < 33; i++) a[i]++;
  for (j = 0, f = 0; j < n; j++) f += a[j];
  printf("taskloop %d last %d s %ld p %ld t %ld tasks %d priv %d i %d\n", f, last, s, p, t, tasks, priv, i);
  return 0;
}
