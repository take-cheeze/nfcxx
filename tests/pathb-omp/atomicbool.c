// omp atomic on a _Bool: C lowers ++ and -- of it to other statements
#include <stdio.h>
_Bool a, b, c = 1, d = 1, e, f = 1;
int main(void)
{
  _Bool v[6];
  int i, n = 0;
#pragma omp atomic capture
  v[0] = ++a;
#pragma omp atomic capture
  v[1] = b++;
#pragma omp atomic capture
  v[2] = --c;
#pragma omp atomic capture
  v[3] = d--;
#pragma omp atomic capture
  { --e; v[4] = e; }
#pragma omp atomic capture
  { v[5] = f; f--; }
  for (i = 0; i < 6; i++) printf("%d", v[i]);
  printf(" %d%d%d%d%d%d\n", a, b, c, d, e, f);
#pragma omp parallel for reduction(+: n) num_threads(4)
  for (i = 0; i < 4001; i++) {
    _Bool w;
#pragma omp atomic capture
    w = --a;
    n += w ? 1 : -1;      // the values alternate
  }
  printf("%d %d\n", a, n);
  return 0;
}
