// omp atomic compare: minimum, maximum and exchange, with capture, weak and fail
#include <stdio.h>
#include <string.h>
int x = 6, n, lo = 1000, hi = -1;
double d, e2;
long double ld;
float f = 3;
unsigned char c = 9;
struct { int a : 5, b : 11; } bf = {3, 100};
static int calls;
static int two(void) { calls++; return 2; }
int main(void)
{
  int v = -1, r, i, wins = 0;
  double nz = -0.0;
#pragma omp atomic compare
  x = x > 8 ? 8 : x;
#pragma omp atomic compare
  if (x > 4) { x = 4; }
#pragma omp atomic compare capture
  v = x = x < 8 ? 8 : x;
  printf("%d %d\n", x, v);
#pragma omp atomic compare capture seq_cst fail(relaxed)
  { v = x; if (x < 12) { x = 12; } }
  printf("%d %d\n", x, v);
#pragma omp atomic compare capture weak
  { r = x == 12; if (r) { x = 20; } }
  printf("%d %d\n", x, r);
#pragma omp atomic compare capture
  { r = x == 12; if (r) { x = 30; } else { v = x; } }
  printf("%d %d %d\n", x, r, v);
#pragma omp atomic compare capture
  if (x == 20) { x = two() + 1; } else { v = x; }
  printf("%d %d %d\n", x, v, calls);
#pragma omp atomic compare      // 0.0 and -0.0 are not the same bytes
  d = d == nz ? 5.0 : d;
  printf("%g\n", d);
#pragma omp atomic compare
  d = d == 0.0 ? 5.0 : d;
  printf("%g\n", d);
#pragma omp atomic compare
  ld = ld == -0.0L ? 5.0L : ld;
  printf("%Lg\n", ld);
#pragma omp atomic compare
  ld = ld == 0.0L ? 5.0L : ld;
  printf("%Lg\n", ld);
#pragma omp atomic compare
  f = 2.5f < f ? 2.5f : f;
#pragma omp atomic compare
  if (c == 9) { c = 250; }
  printf("%g %d\n", f, c);
#pragma omp parallel for reduction(+: wins) private(r) num_threads(4)
  for (i = 0; i < 4000; i++) {
    int k = i * 37 % 4001;
#pragma omp atomic compare
    lo = lo > k ? k : lo;
#pragma omp atomic compare
    if (hi < k) { hi = k; }
#pragma omp atomic compare capture
    { r = n == i / 1000; if (r) { n = n + 1; } }
    wins += r;
#pragma omp atomic update
    bf.b += 1 - (i & 1) * 2;
  }
  printf("%d %d %d %d %d\n", lo, hi, wins == n, bf.a, bf.b);
  return 0;
}
