// reduction(task, ...) of loops one after the other: a thread can run tasks of the next loop before it gets there itself.
#include <stdio.h>
int main(void) {
  int bad = 0, f = 0;
#pragma omp parallel num_threads(4) reduction(+ : bad)
  for (int k = 0; k < 200; k++) {
#pragma omp for schedule(static) reduction(task, + : f)
    for (int z = 0; z < 8; z++)
#pragma omp task in_reduction(+ : f)
      f++;
    if (f != 16 * k + 8) bad++;
#pragma omp for schedule(static, 1) reduction(task, + : f)
    for (int z = 0; z < 8; z++)
#pragma omp task in_reduction(+ : f)
      f++;
    if (f != 16 * k + 16) bad++;
  }
  printf("%d %d\n", f, bad);
  return 0;
}
