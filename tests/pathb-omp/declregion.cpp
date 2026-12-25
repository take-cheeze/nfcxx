// In C++ a declaration is a statement: the region of the directive before it, and the end of its scope.
#include <stdio.h>
#include <omp.h>
int made, ended, runs;
struct K {
  K(int) {
#pragma omp atomic
    made++;
  }
  ~K() {
#pragma omp atomic
    ended++;
  }
};
int run() {
#pragma omp atomic
  runs++;
  return 1;
}
template <class T> void t(T x) {
#pragma omp parallel num_threads(2)
  T y = x, z(run());
}
int main() {
  int e = 5;
#pragma omp parallel num_threads(3)
  K k(1);
  printf("%d %d\n", made, ended);
#pragma omp parallel num_threads(4)
  int e = run();
  printf("%d %d\n", runs, e);
#pragma omp parallel num_threads(4)
#pragma omp single
  [[maybe_unused]] int arr[2] = {run(), run()}, f = [] { return run(); }();
  printf("%d\n", runs);
#pragma omp critical
  struct L { int v; } l = {run()};
  t(3);
  t(K(2));
  printf("%d %d %d\n", runs, made, ended);
#pragma omp parallel num_threads(2)
#pragma omp masked
#pragma omp task firstprivate(e)
  int g = e + run();
  printf("%d\n", runs);
}
