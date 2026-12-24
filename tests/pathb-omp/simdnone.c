/* the variable of a `simd` loop has its value after the loop also when the loop has no iterations: a second loop goes on from there */
#include <stdio.h>
static int a[16];
static int rest (int from, int n, int m)
{
  int i, c = 0;
#pragma omp simd
  for (i = from; i < n; i += 4)
    a[i] += 1;
  for (; i < m; i++)
    c++;
  return c * 100 + i;
}
static int down (int from, int n)
{
  int i = 99;
#pragma omp simd linear (i : -2)
  for (i = from; i > n; i -= 2)
    a[i] += 1;
  return i;
}
static int last (int from, int n)
{
  int i = 99, x = 7;
#pragma omp simd lastprivate (i, x)
  for (i = from; i < n; i++)
    x = i;
  return i * 100 + x;
}
int main (void)
{
  int k;
  for (k = 0; k < 9; k++)
    printf ("%d %d %d\n", rest (0, k & ~3, 9), down (5, k), k > 2 ? last (2, k) : 0);
  return 0;
}
