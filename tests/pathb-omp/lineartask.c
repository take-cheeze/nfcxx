// linear on taskloop simd and on distribute simd
#include <stdio.h>
int main(void)
{
  int d, c = 100, e = 0, u[50], i, s = 0;
  char *p = (char *)u;
#pragma omp parallel num_threads(4)
#pragma omp single
#pragma omp taskloop simd linear(d: 1) linear(c: 5) linear(p: 2) lastprivate(e) grainsize(7)
  for (d = 0; d < 50; d++) { c += 5; p += 2; e = c + 9; u[d] = c; }
  for (i = 0; i < 50; i++) s += u[i];
  printf("%d %d %d %d %d\n", d, c, e, s, (int)(p - (char *)u));
#pragma omp teams num_teams(1)
#pragma omp distribute simd linear(i: 3)
  for (i = 0; i < 50; i += 3) u[i] = i;
  printf("%d %d\n", i, u[48]);
  return 0;
}
