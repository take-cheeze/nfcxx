#include <stdio.h>
#include <omp.h>
int main(void) {
  int i, n = 1, s = 0, t = 0, e = 0, w = 0, l = 0;
  if (n > 5)
#pragma omp parallel num_threads(n + 1) reduction(+ : s)
    s++;
  else
#pragma omp parallel num_threads(n + 2) reduction(+ : e)
    e++;
  for (i = 0; i < 3; i++)
#pragma omp parallel num_threads(i + 1) reduction(+ : t)
    t += 10;
  while (w < 7)
#pragma omp parallel num_threads(n + 1) reduction(+ : w)
    w++;
  switch (n) {
    case 1:
#pragma omp parallel if (n - 1) reduction(+ : l)
      l += 100;
    default:
#pragma omp parallel num_threads(n + n) reduction(+ : l)
      l += 1;
  }
  do
#pragma omp parallel for schedule(static, n * 2) reduction(+ : s)
    for (i = 0; i < 4; i++) s += i;
  while (s < 10);
  if (n == 3)
#pragma omp parallel num_threads(n + 1)
#pragma omp critical
    s = 0;
  n++;
  printf("%d %d %d %d %d %d\n", s, t, e, w, l, n);
  return 0;
}
