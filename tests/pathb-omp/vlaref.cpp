// references to arrays of variable length: private copies, tasks, and target regions, which use the array itself.
#include <cstdio>
#include <omp.h>
static void later(int n, long *sum) {
  int y[n];
  int(&z)[n] = y;
  for (int i = 0; i < n; i++) z[i] = i;
#pragma omp task
  {
    long s = 0;
    for (int i = 0; i < n; i++) s += z[i];
#pragma omp atomic
    *sum += s;
  }
  z[1] = 1000;
}
int main() {
  int n = 6, bad = 0, err = 5, y[n];
  int(&z)[n] = y;
  long sum = 0;
  for (int i = 0; i < n; i++) z[i] = i;
#pragma omp parallel num_threads(4) private(z) reduction(+ : bad)
  {
    int t = omp_get_thread_num();
    for (int i = 0; i < n; i++) z[i] = t + i;
#pragma omp barrier
    for (int i = 0; i < n; i++) bad += z[i] != t + i;
  }
#pragma omp parallel num_threads(4) firstprivate(z) reduction(+ : bad)
  {
    bad += z[5] != 5;
    z[5] = omp_get_thread_num();
#pragma omp barrier
    bad += z[5] != omp_get_thread_num();
  }
  std::printf("%d %d", y[5], bad);
#pragma omp target
  z[3] = 7;
#pragma omp target map(alloc : z) map(from : err)
  err = z[3]++;
  std::printf(" %d %d", err, y[3]);
#pragma omp parallel num_threads(4)
#pragma omp single
  for (int i = 0; i < 10; i++) later(5 + i, &sum);
#pragma omp parallel for num_threads(4) reduction(+ : z)
  for (int i = 0; i < 12; i++) z[i % n]++;
  std::printf(" %ld %d %d\n", sum, y[0], y[5]);
}
