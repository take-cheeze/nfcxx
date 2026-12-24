// ordered(n) with collapse, `ordered doacross(...)`, omp_cur_iteration, and `ordered` alone with `doacross` in it
#include <stdio.h>
#define N 12
int a[N][N][N], bad;
int seen(int *p) { int v;
#pragma omp atomic read
  v = *p;
  return v; }
void done(int *p) {
#pragma omp atomic write
  *p = 1; }
void clear(void) { for (int i = 0; i < N * N * N; i++) ((int *)a)[i] = 0; }
#define CHECK(c) if (!(c)) _Pragma("omp atomic") bad++
int main(void) {
  int i, j, k;
#pragma omp parallel for collapse(2) ordered(3) schedule(static, 2) private(k) lastprivate(i, j)
  for (i = 0; i < N; i++)
    for (j = N - 1; j > 0; j -= 2)
      for (k = 0; k < N; k += 3) {
#pragma omp ordered depend(sink: i - 1, j + 2, k - 3) depend(sink: i, j + 2, k)
        if (i > 0 && j + 2 < N && k >= 3) CHECK(seen(&a[i - 1][j + 2][k - 3]));
        if (j + 2 < N) CHECK(seen(&a[i][j + 2][k]));
        done(&a[i][j][k]);
#pragma omp ordered depend(source)
      }
  printf("%d %d %d\n", bad, i, j);
  clear();
#pragma omp parallel for collapse(2) ordered(3) schedule(dynamic, 5)
  for (i = 0; i < N; i++)
    for (j = 0; j < N; j++)
      for (int k = 0; k < N; k++) {
#pragma omp ordered doacross(sink: omp_cur_iteration - 1)
        if (i + j + k > 0) CHECK(seen(&((int *)a)[(i * N + j) * N + k - 1]));
        done(&a[i][j][k]);
#pragma omp ordered doacross(source: omp_cur_iteration)
      }
  printf("%d\n", bad);
  clear();
#pragma omp parallel for collapse(2) ordered(2) schedule(guided)
  for (i = 0; i < N; i++)
    for (j = 0; j < N; j++) {
#pragma omp ordered doacross(sink: i - 1, j)
      if (i > 0) CHECK(seen(&a[i - 1][j][0]));
      done(&a[i][j][0]);
#pragma omp ordered doacross(source:)
    }
  printf("%d\n", bad);
  clear();
  int order = 0;
#pragma omp parallel for ordered schedule(static, 1)
  for (i = 0; i < N * N; i++) {
#pragma omp ordered doacross(sink: i - 1)
    if (order++ != i) bad++;
#pragma omp ordered doacross(source:)
  }
  printf("%d %d\n", bad, order);
  order = 0;
#pragma omp parallel for ordered(10) schedule(dynamic)
  for (i = 0; i < N; i++)
#define L(x) for (int x = 0; x < 1; x++)
    L(b) L(c) L(d) L(e) L(f) L(g) L(h) L(l)
      for (int k = 0; k < 3; k++) {
#pragma omp ordered doacross(sink: omp_cur_iteration - 1)
        if (order++ != i * 3 + k) bad++;
#pragma omp ordered doacross(source:)
      }
  printf("%d %d\n", bad, order);
  return 0;
}
