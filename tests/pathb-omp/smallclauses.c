/* Clauses that are hints, and lists written with commas. */
#include <omp.h>
#include <stdio.h>
int a[64], s, n;
static const char *who(void) {
  const char *r = 0;
#pragma omp parallel num_threads(2) firstprivate(__func__)
#pragma omp master
  r = __func__;
  return r;
}
int main(void) {
  int i, x = 1, y = 2, last = -1, *p = a;
#pragma omp parallel num_threads(2) allocate(x) firstprivate(x)
#pragma omp atomic
  n += x;
#pragma omp parallel for simd num_threads(2) nontemporal(a) aligned(p: 4) simdlen(4), safelen(8)
  for (i = 0; i < 64; i++) p[i] = i;
#pragma omp parallel num_threads(2)
#pragma omp master taskloop simd nontemporal(a) reduction(+: s) allocate(s)
  for (i = 0; i < 64; i++) s += a[i];
#pragma omp simd linear(x: step(y + 1), val) lastprivate(last)
  for (i = 0; i < 10; i++) { last = x; x += 3; }
#pragma omp parallel num_threads(2)
#pragma omp single
  {
#pragma omp taskgroup allocate(s) task_reduction(+: s)
#pragma omp task in_reduction(+: s)
    s += 1000;
  }
#pragma omp parallel num_threads(2)
  {
#pragma omp cancellation point, parallel
#pragma omp cancel, parallel if(0)
#pragma omp atomic
    n += 10;
  }
#pragma omp parallel num_threads(2) allocate(align(2 * sizeof(double)), allocator(omp_default_mem_alloc): y) private(y)
  {
    y = (int)((unsigned long)&y % 16);
#pragma omp atomic
    n += y;
  }
#pragma omp parallel for simd ordered num_threads(2)
  for (i = 0; i < 3; i++)
#pragma omp ordered simd
    ;
  printf("%d %d %d %d %s\n", n, s, x, last, who());
  return 0;
}
