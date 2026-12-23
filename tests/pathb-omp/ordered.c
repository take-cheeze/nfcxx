#include <omp.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
static int tp, tparr[3];
#pragma omp threadprivate(tp, tparr)
static char buf[4096];
static void put(int i) { sprintf(buf + strlen(buf), "%d ", i); }
static int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
int main(void) {
  int i, j, n = 24, bad = 0, x = 0, y[2] = { 0, 0 };
  static int g[24][24], w[24];
#pragma omp parallel for ordered schedule(dynamic, 2)
  for (i = 0; i < n; i++) {
    int q = fib(n - i > 15 ? 15 : n - i);
#pragma omp ordered
    put(i + 0 * q);
  }
  puts(buf); buf[0] = 0;
#pragma omp parallel
  {
#pragma omp for ordered
    for (i = 10; i > 0; i -= 3)
#pragma omp ordered threads
      put(i);
#pragma omp for ordered schedule(static, 1)
    for (i = 0; i < 9; i++) {
      if (i % 2) continue;
#pragma omp ordered
      put(100 + i);
    }
#pragma omp for ordered schedule(runtime) collapse(2)
    for (i = 0; i < 3; i++) for (j = 0; j < 3; j++) {
#pragma omp ordered
      put(10 * i + j);
    }
#pragma omp for ordered schedule(guided)
    for (i = 0; i < 9; i++) {
#pragma omp ordered
      put(-i);
    }
  }
  puts(buf);
  /* doacross */
  for (i = 0; i < 24; i++) g[i][0] = g[0][i] = 1;
#pragma omp parallel for ordered(2) schedule(static, 1)
  for (i = 1; i < 24; i++)
    for (j = 1; j < 24; j++) {
#pragma omp ordered depend(sink: i - 1, j) depend(sink: i, j - 1)
      g[i][j] = (g[i - 1][j] + g[i][j - 1]) % 10007;
#pragma omp ordered depend(source)
    }
  printf("across %d\n", g[23][23]);
  w[0] = w[1] = 1;
#pragma omp parallel for ordered(1) schedule(dynamic)
  for (i = 2; i < 24; i += 2) {
#pragma omp ordered depend(sink: i - 2) depend(sink: i - 1)
    w[i] = w[i - 2] + 3;
#pragma omp ordered depend(source)
  }
  printf("chain %d\n", w[22]);
  /* copyin, copyprivate */
  tp = 42; tparr[0] = 1; tparr[2] = 9;
#pragma omp parallel num_threads(4) copyin(tp, tparr) reduction(+: bad)
  {
    int mine = -1, m2[3] = { 0, 0, 0 };
    if (tp != 42 || tparr[0] != 1 || tparr[2] != 9) bad++;
    tp += omp_get_thread_num();
#pragma omp barrier
#pragma omp single copyprivate(tp, mine, m2)
    { tp = 1000; mine = 17; m2[1] = 6; }
    if (tp != 1000 || mine != 17 || m2[1] != 6) bad++;
#pragma omp single copyprivate(mine)
    mine++;
    bad += mine != 18;
  }
  printf("copies bad %d tp %d\n", bad, tp);
  /* scope, masked, parallel master */
#pragma omp parallel num_threads(4)
  {
#pragma omp scope reduction(+: x)
    x += 1 + omp_get_thread_num();
#pragma omp masked filter(2)
    y[0] = omp_get_thread_num();
  }
#pragma omp parallel masked filter(1) num_threads(3)
  y[1] = 10 * omp_get_num_threads() + omp_get_thread_num();
  printf("scope %d %d %d\n", x, y[0], y[1]);
  return 0;
}
