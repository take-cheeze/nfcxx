// arrays of variable length: private copies, reductions, and the copies that tasks take.
#include <stdio.h>
#include <string.h>
#include <omp.h>
static int queens(const char *a, int n, int pos) {
  char b[pos + 1];      // the task copies it: this function may have returned when it runs
  int i, j, c = 0;
  memcpy(b, a, pos);
  for (i = 0; i < n; i++) {
    for (j = 0; j < pos; j++) if (b[j] == i || b[j] == i + pos - j || i == b[j] + pos - j) break;
    if (j < pos) continue;
    if (pos == n - 1) { c++; continue; }
    b[pos] = (char)i;
#pragma omp task shared(c)
    {
      int r = queens(b, n, pos + 1);
#pragma omp atomic
      c += r;
    }
  }
#pragma omp taskwait
  return c;
}
static int f(int n, int m) {
  int a[n], b[n][m], c[n], d[n], i, j, bad = 0;
  long s[n];
  for (i = 0; i < n; i++) { a[i] = i; c[i] = 100 + i; d[i] = -1; s[i] = i; for (j = 0; j < m; j++) b[i][j] = i * j; }
#pragma omp parallel private(a, i, j) firstprivate(b) num_threads(4) reduction(+ : bad, s)
  {
    int t = omp_get_thread_num();
    for (i = 0; i < n; i++) a[i] = i + t;
    for (i = 0; i < n; i++) for (j = 0; j < m; j++) { bad += b[i][j] != i * j; b[i][j] += t; }
#pragma omp barrier
    for (i = 0; i < n; i++) { bad += a[i] != i + t; s[i] += 1; for (j = 0; j < m; j++) bad += b[i][j] != i * j + t; }
  }
#pragma omp parallel for firstprivate(c) lastprivate(c, d) num_threads(3) private(j)
  for (i = 0; i < 9; i++) for (j = 0; j < n; j++) { d[j] = i + j; c[j] = i == 8 ? 7 * j : c[j]; }
  for (i = 0; i < n; i++) bad += a[i] != i || b[i][m - 1] != i * (m - 1) || c[i] != 7 * i || d[i] != 8 + i || s[i] != i + 4;
#pragma omp parallel num_threads(4)
#pragma omp single
  {
#pragma omp taskgroup task_reduction(+ : s)
    for (i = 0; i < 8; i++)
#pragma omp task in_reduction(+ : s) firstprivate(a, i) shared(d)
    { a[0] += i; s[n - 1] += a[0]; }
#pragma omp taskloop firstprivate(c) lastprivate(c) grainsize(2)
    for (i = 0; i < 6; i++) c[1] = c[1] >= 7 ? c[1] + i : -1000;
  }
  return bad * 1000000 + (int)s[n - 1] * 100 + c[1];
}
int main(void) {
  int q;
#pragma omp parallel num_threads(4)
#pragma omp single
  q = queens("", 6, 0);
  printf("%d %d %d\n", q, f(5, 3), f(70, 40));
  return 0;
}
