// omp section right before an if, a switch or a loop (C has a block of its own around these)
#include <stdio.h>
int x, y, w;
int main(void)
{
  int a[4] = {1, 0, 1, 1}, i;
#pragma omp parallel sections lastprivate(conditional: x, y) num_threads(3)
  {
    if (a[0]) x = 1;
#pragma omp section
    if (a[1]) x = 2;
#pragma omp section
    switch (a[2]) { case 1: y = 5; }
#pragma omp section
    do w++; while (w < 3);
#pragma omp section
    if (a[3]) x = 4; else y = 6;
  }
  printf("%d %d %d\n", x, y, w);
#pragma omp parallel for private(i)
  for (i = 0; i < 4; i++)
#pragma omp critical
    if (a[i]) w++;
  printf("%d\n", w);
  return 0;
}
