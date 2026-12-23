#include <cstdio>
#include <omp.h>
struct Q { omp_depend_t d; int v; };
template <class T> int f(T n) { Q q; T a = 0, b = 0; q.v = 0;
#pragma omp parallel
#pragma omp single
  {
#pragma omp depobj(q.d) depend(inout: a)
#pragma omp task depend(depobj: q.d) shared(a)
    a = n;
#pragma omp task depend(mutexinoutset: a, q.v) shared(a, b)
    b += a * 2;
#pragma omp task depend(mutexinoutset: a) shared(a, b)
    b += a * 3;
#pragma omp depobj(q.d) destroy
#pragma omp taskwait
  }
  return int(b); }
int main() { printf("%d %d\n", f(3), f(4L)); }
