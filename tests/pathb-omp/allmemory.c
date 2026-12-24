// depend(inout: omp_all_memory) with an iterator and next to other kinds; thread_limit on target.
#include <omp.h>
#include <stdio.h>
extern int usleep(unsigned);
int main(void) {
  int a[4] = { 0 }, r = -1, q = -1, m = 0, lim = 0;
#pragma omp parallel num_threads(4)
#pragma omp single
  {
#pragma omp task shared(a) depend(out : a[0])
    { usleep(3000); a[0] = 1; }
#pragma omp task shared(a) depend(out : a[1])
    { usleep(3000); a[1] = 1; }
#pragma omp task shared(a, r) depend(iterator(j = 0 : 3), inout : omp_all_memory)
    { usleep(2000); r = a[0] + a[1]; }
#pragma omp task shared(a, r) depend(iterator(j = 0 : 3), in : a[j])
    { r += 10; usleep(3000); a[2] = 5; }
#pragma omp task shared(a, q, m) depend(out : omp_all_memory) depend(mutexinoutset : m)
    { usleep(2000); q = a[2]; }
#pragma omp task shared(q, r) depend(in : r)
    q += r;
  }
#pragma omp target thread_limit(6) map(from : lim)
  lim = omp_get_thread_limit();
  printf("%d %d %d\n", r, q, lim);
  return 0;
}
