// collapse of loops whose bounds depend on an outer loop's variable; order(reproducible) runs the same iterations on the same threads.
#include <omp.h>
#include <stdio.h>
int main(void) {
  int i, j, k, n = 0, s = 0, bad = 0, seen[20][20] = { { 0 } }, who[64], lo = 2;
#pragma omp parallel for collapse(2) reduction(+ : n, s) num_threads(4)
  for (i = 0; i < 17; i++)
    for (j = i; j < 20; j++) { n++; s += i * j; seen[i][j]++; }
  for (i = 0; i < 20; i++) for (j = 0; j < 20; j++) bad += seen[i][j] != (i < 17 && j >= i);
  printf("%d %d", n, s);
  n = s = 0;
#pragma omp parallel for collapse(3) reduction(+ : n, s) lastprivate(i, j, k) num_threads(3)
  for (i = 10; i > lo; i -= 2)
    for (j = 2 * i + 1; j >= 5; j--)
      for (k = 0; k < 12 - i; k += 2) { n++; s += i + j * k; }
  printf(" %d %d %d %d %d", n, s, i, j, k);
  n = 0;
#pragma omp parallel for collapse(2) reduction(+ : n) num_threads(4)
  for (i = 0; i < 4; i++)
    for (j = i; j < 0; j++) n++;
#pragma omp parallel num_threads(3)
#pragma omp single
#pragma omp taskloop collapse(2) reduction(+ : n)
  for (i = 0; i < 6; i++)
    for (j = 0; j <= i; j++) n++;
  printf(" %d", n);
#pragma omp parallel num_threads(4)
  {
    int t = omp_get_thread_num();
#pragma omp for order(reproducible : concurrent)
    for (i = 0; i < 64; i++) who[i] = t;
#pragma omp for order(reproducible : concurrent) reduction(+ : bad)
    for (i = 0; i < 64; i++) bad += who[i] != t;
  }
  printf(" %d\n", bad);
  return 0;
}
