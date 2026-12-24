/* pointers to arrays of variable length as loop variables: each form of the increment and the end */
#include <stdio.h>
static int cells[40][6];
static void run (int n)
{
  int (*lo)[n] = (int (*)[n]) cells, (*hi)[n] = (int (*)[n]) cells[40], (*p)[n], (*top)[n] = (int (*)[n]) cells[39];
#pragma omp parallel num_threads (4)
  {
#pragma omp for
    for (p = lo; p != hi; p++) (*p)[0] += 1;
#pragma omp for
    for (p = top; p != lo; p--) (*p)[1] += 1;
#pragma omp for
    for (p = lo; p != hi; p = 1 + p) (*p)[2] += 1;
#pragma omp for
    for (p = top; p != lo; p = -1 + p) (*p)[3] += 1;
#pragma omp for schedule (dynamic)
    for (p = lo; p < hi; p += 3) (*p)[4] += 1;
#pragma omp for schedule (guided)
    for (p = top; p >= lo; p -= n - 4) (*p)[5] += 1;
#pragma omp for
    for (p = lo; p < hi; ++p) (*p)[0] += 2;
#pragma omp for
    for (p = top; p > lo; --p) (*p)[1] += 2;
  }
  p = 0;
#pragma omp parallel for lastprivate (p) num_threads (3)
  for (p = lo; p <= top; p += 7) (*p)[0] += 4;
  printf ("%d\n", (int) (p - lo));
}
int main (void)
{
  int i;
  run (6);
  for (i = 0; i < 40; i++) printf ("%d%d%d%d%d%d ", cells[i][0], cells[i][1], cells[i][2], cells[i][3], cells[i][4], cells[i][5]);
  printf ("\n");
  return 0;
}
