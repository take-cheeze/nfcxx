/* every form of atomic, on every size of object */
#include <omp.h>
#include <stdio.h>
#define N 2000
struct s { char c; short h[3]; float f; double d; long double ld; };
static struct s g[2];
static int calls;
static int two(void) { calls++; return 2; }
int main(void)
{
  int i, x = 0, y = 1000000, bitsum = 0, m = 0, v, w = 0, ord = 0, *px = &x;
  unsigned char uc = 0;
  unsigned long ul = 0;
  double d = 0;
  float *fp = &g[1].f;
  int seen[N + 1];
  for (i = 0; i <= N; i++) seen[i] = 0;
  omp_set_num_threads(4);
#pragma omp parallel for private(v)
  for (i = 0; i < N; i++) {
#pragma omp atomic
    x++;
#pragma omp atomic update
    (*px) += 2;
#pragma omp atomic
    y = y - 3;
#pragma omp atomic seq_cst
    bitsum = 1 ^ bitsum;
#pragma omp atomic
    uc += 3;
#pragma omp atomic
    ul |= 1ul << (i % 64);
#pragma omp atomic
    d += 0.5;
#pragma omp atomic
    *fp += 1.0f;
#pragma omp atomic
    g[1].h[i % 3] += (short)1;
#pragma omp atomic
    g[1].ld += 1;
#pragma omp atomic
    --g[0].c;
#pragma omp atomic capture
    v = ord++;
    seen[v]++;
#pragma omp atomic capture
    { w += 2; v = w; }
    if (v & 1) seen[N] = 99;
#pragma omp atomic read
    v = x;
    if (v < 0) seen[N] = 98;
#pragma omp atomic write
    m = i + 0 * v;
  }
  for (i = 0; i < N; i++) if (seen[i] != 1) seen[N]++;
  printf("%d %d %d %d %lx %g %g %d %d %d %Lg %d %d %d %d\n", x, y, bitsum, uc, ul, d, g[1].f, g[1].h[0], g[1].h[1], g[1].h[2], g[1].ld,
         g[0].c, ord, w, seen[N]);
  m = 5;
#pragma omp atomic capture
  { v = m; m = 9; }
  printf("exchange %d %d\n", v, m);
#pragma omp atomic capture
  v = m *= 3;
  printf("capture %d %d\n", v, m);
#pragma omp atomic
  m += two();
  printf("once %d %d\n", calls, m);
#pragma omp atomic
  px += 1;
  printf("pointer %d\n", (int)(px - &x));
  m = 100;
#pragma omp atomic
  m = 7 - m;
  printf("reversed %d\n", m);
#pragma omp atomic
  m <<= 1;
#pragma omp atomic
  m /= 5;
  printf("other operators %d\n", m);
  return 0;
}
