// omp atomic: x = x OP e1 OP e2, operands with calls (once for each mention), bool, and volatile x = x
#include <cstdio>
int x = 6, cnt;
static int foo() { return cnt++; }
bool b1, b2, b3 = true, b4 = true;
volatile int vol = 3;
int main()
{
  int v = 0, *p = &x;
  bool q[4];
#pragma omp atomic
  x = x + 7 + 6;
#pragma omp atomic
  x = x * 4 / 2;
  printf("%d\n", x);
#pragma omp atomic capture
  { v = x; x = x | 1 ^ 2; }
  printf("%d %d\n", v, x);
#pragma omp atomic update
  p[foo() & 0] = 16 + 6 - p[foo() & 0];
  printf("%d %d\n", x, cnt);
#pragma omp atomic capture
  v = p[foo() & 0] = 12 * 1 / 2 + (foo(), 0) + p[foo() & 0];
  printf("%d %d %d\n", x, v, cnt);
#pragma omp atomic capture
  { p[foo() & 0] += 6; v = p[foo() & 0]; }
  printf("%d %d %d\n", x, v, cnt);
#pragma omp atomic capture
  q[0] = b1 |= 1;
#pragma omp atomic capture
  { q[1] = b2; b2 |= 1; }
#pragma omp atomic capture
  { b3 = b3 ^ 1; q[2] = b3; }
#pragma omp atomic capture
  { q[3] = b4; b4 = b4 & false; }
  printf("%d%d%d%d %d%d%d%d\n", q[0], q[1], q[2], q[3], b1, b2, b3, b4);
  int n = 0;
#pragma omp parallel for num_threads(4)
  for (int i = 0; i < 4000; i++) {
#pragma omp atomic
    n = n + (i & 1) + 1;
  }
  vol = vol;      // read and written
  printf("%d %d\n", n, vol);
}
