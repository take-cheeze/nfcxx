/* worksharing loops: every schedule, both directions, unsigned, pointers, collapse, lastprivate, empty loops */
#include <limits.h>
#include <omp.h>
#include <stdio.h>
#include <string.h>
#define N 1000
#define CHUNK 3
static int hit[N * 4];
static int check(const char *what, int n, int step)
{
  int i, bad = 0;
  for (i = 0; i < N * 4; i++) if (hit[i] != (i < n && i % step == 0)) bad++;
  printf("%s %s\n", what, bad ? "BAD" : "ok");
  memset(hit, 0, sizeof hit);
  return bad;
}
static void mark(int i)
{
#pragma omp atomic
  hit[i]++;
}
int main(void)
{
  int i, j, k, last = -1, n = N, step = 7;
  unsigned u;
  long l;
  short sh;
  signed char c;
  int *p, a[100];
#pragma omp parallel for
  for (i = 0; i < n; i++) mark(i);
  check("static", n, 1);
#pragma omp parallel for schedule(static, CHUNK * 2 - 1)
  for (i = 0; i < n; i++) mark(i);
  check("static chunk", n, 1);
#pragma omp parallel for schedule(dynamic)
  for (i = 0; i < n; i++) mark(i);
  check("dynamic", n, 1);
#pragma omp parallel for schedule(monotonic: dynamic, n / 100)
  for (i = 0; i < n; i++) mark(i);
  check("dynamic chunk", n, 1);
#pragma omp parallel for schedule(guided) num_threads(3)
  for (i = 0; i < n; i++) mark(i);
  check("guided", n, 1);
#pragma omp parallel for schedule(runtime)
  for (i = 0; i < n; i++) mark(i);
  check("runtime", n, 1);
#pragma omp parallel for schedule(auto) private(j)
  for (i = 0; i < n; i++) { j = i; mark(j); }
  check("auto", n, 1);
#pragma omp parallel for lastprivate(i)
  for (i = n - 1; i >= 0; i--) mark(i);
  printf("down %d\n", i); check("down", n, 1);
#pragma omp parallel for lastprivate(i, last)
  for (i = 0; i < n; i += step) { mark(i); last = i; }
  printf("step %d %d\n", i, last); check("step", n, 7);
#pragma omp parallel for schedule(dynamic, 4) lastprivate(last)
  for (i = n - n % step; i > -1; i = i - step) { mark(i); last = i; }
  printf("step down %d\n", last); check("step down", n, 7);
#pragma omp parallel for
  for (i = 0; n > i; i = 1 + i) mark(i);
  check("swapped", n, 1);
#pragma omp parallel for
  for (i = 0; i <= n - 1; ++i) mark(i);
  check("le", n, 1);
#pragma omp parallel for
  for (i = 0; i != n; ++i) mark(i);
  check("ne", n, 1);
#pragma omp parallel for
  for (u = UINT_MAX - 5; u < UINT_MAX; u++) mark((int)(u - (UINT_MAX - 5)));
  check("unsigned", 5, 1);
#pragma omp parallel for
  for (i = INT_MIN; i <= INT_MIN + 9; i++) mark(i - INT_MIN);
  check("int min", 10, 1);
#pragma omp parallel for schedule(guided)
  for (l = -5000000000L; l < -4999999000L; l += 1) mark((int)(l + 5000000000L));
  check("long", 1000, 1);
#pragma omp parallel for
  for (sh = 0; sh < 300; sh++) mark(sh);
  check("short", 300, 1);
#pragma omp parallel for schedule(static, 9)
  for (c = 100; c > -100; c -= 2) mark(100 - c);
  check("char", 200, 2);
#pragma omp parallel for
  for (p = a; p < a + 100; p++) mark((int)(p - a));
  check("pointer", 100, 1);
#pragma omp parallel for schedule(dynamic)
  for (p = &a[99]; p >= a; p -= 3) mark((int)(p - a));
  check("pointer down", 100, 3);
#pragma omp parallel for collapse(2)
  for (i = 0; i < 20; i++)
    for (j = 0; j < 50; j++) mark(i * 50 + j);
  check("collapse 2", n, 1);
#pragma omp parallel for collapse(3) schedule(dynamic, 11) lastprivate(k)
  for (i = 0; i < 10; i++)
    for (j = 9; j >= 0; --j)
      for (k = 0; k < 20; k += 2) { mark(i * 100 + j * 10 + k / 2); }
  printf("collapse 3 %d\n", k); check("collapse 3", n, 1);
#pragma omp parallel for lastprivate(last)
  for (i = 5; i < 5; i++) { mark(i); last = 77; }
  check("empty", 0, 1);
#pragma omp parallel for schedule(dynamic)
  for (i = 5; i < 1; i++) mark(i);
  check("empty dynamic", 0, 1);
#pragma omp parallel for
  for (i = 0; i < n; i++) { if (i % 3 == 0) { mark(i); continue; } mark(i); }
  check("continue", n, 1);
  i = 42; j = 5;
#pragma omp parallel for firstprivate(j) lastprivate(j)
  for (i = 0; i < 10; i++) j += i == 9 ? 100 : 0;
  printf("first and last private %d\n", j);
#pragma omp parallel
  {
#pragma omp for nowait
    for (i = 0; i < n; i++) mark(i);
#pragma omp for schedule(dynamic, 5)
    for (i = 0; i < n; i++) mark(i + n);
#pragma omp for schedule(static, 1)
    for (int q = 0; q < n; q++) mark(q + 2 * n);
#pragma omp for schedule(guided, 2) nowait
    for (int q = 0; q < n; q++) mark(q + 3 * n);
  }
  check("nowait", 4 * n, 1);
  {
    int s = 0;
#pragma omp simd reduction(+:s) safelen(8)
    for (i = 0; i < n; i++) s += i;
#pragma omp parallel for simd reduction(+:s) aligned(p) simdlen(4)
    for (i = 0; i < n; i++) s += i;
#pragma omp simd collapse(2) private(k) lastprivate(j)
    for (i = 0; i < 3; i++) for (j = 0; j < 4; j++) { k = i; hit[0] += k; }
    printf("simd %d %d %d\n", s, hit[0], j);
  }
  return 0;
}
