// the value of the loop's variable after `loop` and `simd` (it is lastprivate), and what a `loop` without `bind` belongs to
#include <stdio.h>
int r[100];
int main(void) { int i, j;
  i = 77;
#pragma omp parallel loop
  for (i = 0; i < 50; i += 3) r[i]++;
  printf("%d\n", i); i = 77;
#pragma omp teams loop
  for (i = 0; i < 50; i += 3) r[i]++;
  printf("%d\n", i); i = 77;
#pragma omp loop bind(thread)
  for (i = 0; i < 50; i += 3) r[i]++;
  printf("%d\n", i); i = 77;
#pragma omp simd
  for (i = 0; i < 50; i += 3) r[i]++;
  printf("%d\n", i); i = 77;
#pragma omp parallel for simd
  for (i = 0; i < 50; i += 3) r[i]++;
  printf("%d\n", i); i = 77;
#pragma omp parallel
#pragma omp for simd
  for (i = 0; i < 50; i += 3) r[i]++;
  printf("%d\n", i); i = 77;
#pragma omp parallel
#pragma omp loop private(i)
  for (i = 0; i < 50; i += 3) r[i]++;
  printf("%d\n", i); i = 77; j = 77;
#pragma omp simd collapse(2)
  for (i = 0; i < 50; i += 3) for (j = 0; j < 4; j++) r[i]++;
  printf("%d %d\n", i, j); i = 77; j = 77;
#pragma omp parallel loop collapse(2)
  for (i = 0; i < 50; i += 3) for (j = 0; j < 4; j++) r[i]++;
  printf("%d %d\n", i, j);  i = 77; j = 77;
#pragma omp parallel for simd collapse(2)
  for (i = 0; i < 50; i += 3) for (j = 0; j < 4; j++) r[i]++;
  printf("%d %d\n", i, j); i = 77;
#pragma omp taskloop simd
  for (i = 0; i < 50; i += 3) r[i]++;
  printf("%d\n", i); i = 77;
#pragma omp master
#pragma omp loop
  for (i = 0; i < 50; i += 3) r[i]++;
  printf("%d\n", i); i = 77;
#pragma omp teams distribute parallel for simd
  for (i = 0; i < 50; i += 3) r[i]++;
  printf("%d\n", i); i = 77;
#pragma omp teams distribute simd
  for (i = 0; i < 50; i += 3) r[i]++;
  printf("%d\n", i);
}
