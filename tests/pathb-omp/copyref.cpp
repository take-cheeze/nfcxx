// Copies of a class whose copy constructor takes a reference that is not const, and of what a reference to a static object means; memory
// for the variables of a task reduction with an alignment.
#include <cstdint>
#include <cstdio>
#include <omp.h>
struct A {
  static int n;
  A() {}
  A(A &) { n++; }
  A(int);
};
int A::n;
struct D {
  A a;
  int k = 4;
};
struct Q {
  int v;
  Q(int v) : v(v) {}
  Q(const Q &o) : v(o.v + 1) {}
};
Q file(10);
void implicit() {
  Q &q = file;
#pragma omp task if (0)
  printf("%d\n", q.v);
}
int main() {
  D d;
#pragma omp parallel firstprivate(d) num_threads(1)
  d.k++;
  printf("%d %d\n", d.k, A::n);
#pragma omp task firstprivate(d) if (0)
  d.k++;
  printf("%d %d\n", d.k, A::n);
  implicit();
  int x = 0, y = 0, bad = 0;
#pragma omp parallel num_threads(3)
#pragma omp single
#pragma omp taskgroup task_reduction(+ : x, y) allocate(align(128) : x) allocate(omp_low_lat_mem_alloc : y)
  for (int i = 0; i < 20; i++)
#pragma omp task in_reduction(+ : x, y) shared(bad)
  {
    if ((uintptr_t)&x % 128 != 0) {
#pragma omp atomic
      bad++;
    }
    x += i;
    y++;
  }
  printf("%d %d %d\n", x, y, bad);
}
