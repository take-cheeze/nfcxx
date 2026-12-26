/* `scan init_complete`: a part of the loop's body before the scan phase that sets the variables of the input phase */
#include <stdio.h>

int main(void) {
  int a[10], b[10], s = 5, i, t;
  for (i = 0; i < 10; i++) a[i] = i + 1;
#pragma omp parallel for reduction(inscan, + : s) num_threads(3)
  for (i = 0; i < 10; i++) {
    int t = a[i] * 2;
#pragma omp scan init_complete
    b[i] = s;
#pragma omp scan exclusive(s)
    s += t;
  }
  for (i = 0; i < 10; i++) printf("%d ", b[i]);
  printf("%d\n", s);

  s = 0;
#pragma omp parallel for simd reduction(inscan, + : s) num_threads(2) private(t)
  for (i = 0; i < 10; i++) {
    t = a[i];
#pragma omp scan init_complete(1)
    { b[i] = s; }
#pragma omp scan exclusive(s)
    s += t;
  }
  printf("%d %d\n", b[9], s);

  s = 0;
#pragma omp simd reduction(inscan, + : s)
  for (i = 0; i < 10; i++) {
    int t = a[i];
#pragma omp scan init_complete
    s += t;
#pragma omp scan inclusive(s)
    b[i] = s;
  }
  printf("%d %d\n", b[8], s);

  /* other directives before the `scan` line */
  s = 0;
#pragma omp parallel for reduction(inscan, + : s) num_threads(2)
  for (int i = 0; i < 6; i++) {
    int t = 0;
#pragma omp simd
    for (int j = 0; j < 2; j++) t += a[i];
#pragma omp critical
    t++;
    s += t;
#pragma omp scan inclusive(s)
    b[i] = s;
  }
  printf("%d %d\n", b[5], s);
}
