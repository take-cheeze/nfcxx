#include <omp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int g_scalar = 5, g_arr[8];
#pragma omp declare target
static int g_dev = 7;
static int twice(int x) { return 2 * x; }
#pragma omp end declare target
static int linked = 3;
#pragma omp declare target(linked)
struct pt { int x, y; };
static long tg(int *a, int n) {
  long s = 0;
  int k = 1, i;
  double w = 2.5;
  struct pt p = { 1, 2 };
#pragma omp target map(tofrom: a[0:n]) map(from: s)
  {
    s = 0;
    for (int j = 0; j < n; j++) { a[j] = twice(a[j]); s += a[j]; }
    k = 100; w = 9; p.x = 50;            /* k and w are firstprivate, p is mapped */
    g_scalar = 77; g_arr[1] = 4; g_dev = 8; linked = 4;
  }
  printf("target %ld k=%d w=%g p=%d g=%d %d %d %d\n", s, k, w, p.x, g_scalar, g_arr[1], g_dev, linked);
#pragma omp target defaultmap(tofrom: scalar)
  k++;
  printf("defaultmap %d\n", k);
#pragma omp target map(tofrom: k) private(i) firstprivate(w)
  { i = 3; w += i; k += (int)w; }
  printf("map %d %g\n", k, w);
#pragma omp target teams distribute parallel for reduction(+: s) map(tofrom: s) num_teams(3) thread_limit(2)
  for (i = 0; i < n; i++) s += a[i];
  printf("ttdpf %ld\n", s);
#pragma omp target parallel for reduction(max: k) schedule(dynamic, 3)
  for (i = 0; i < n; i++) if (a[i] > k) k = a[i];
  printf("tpf %d\n", k);
#pragma omp target teams distribute collapse(2) reduction(+: k)
  for (i = 0; i < 6; i++) for (int j = 0; j < 7; j++) k += i * j;
  printf("ttd %d\n", k);
#pragma omp target simd
  for (i = 0; i < n; i++) a[i]++;
#pragma omp target parallel num_threads(3)
#pragma omp single
  a[0] = omp_get_num_threads();
#pragma omp target teams loop
  for (i = 1; i < n; i++) a[i]++;
#pragma omp target data map(tofrom: a[0:n])
  {
#pragma omp target enter data map(to: k)
#pragma omp target update from(a[0:n])
#pragma omp target exit data map(delete: k)
    a[1] += 1000;
  }
  for (i = 0, s = 0; i < n; i++) s += a[i];
  printf("sum %ld a0 %d\n", s, a[0]);
  return s;
}
static void host_teams(void) {
  int seen[4] = { 0 }, nt = 0, x = 1, last = -1, i, cover[100];
  long sum = 0;
#pragma omp teams num_teams(4) thread_limit(2) firstprivate(x) reduction(+: sum)
  {
    x += omp_get_team_num();
    sum += x;
    seen[omp_get_team_num()]++;
    if (omp_get_team_num() == 0) nt = omp_get_num_teams();
  }
  printf("teams %d %d%d%d%d sum %ld\n", nt, seen[0], seen[1], seen[2], seen[3], sum);
  memset(cover, 0, sizeof cover);
#pragma omp teams num_teams(3)
  {
#pragma omp distribute dist_schedule(static, 7) lastprivate(last)
    for (i = 0; i < 100; i++) { cover[i] += 1; last = i; }
#pragma omp distribute parallel for num_threads(2) schedule(static, 3)
    for (i = 0; i < 100; i++) cover[i] += 10;
#pragma omp distribute parallel for num_threads(2) dist_schedule(static, 9) schedule(guided)
    for (i = 99; i >= 0; i -= 2) cover[i] += 100;
  }
  for (i = 0, sum = 0; i < 100; i++) sum += cover[i] == (i % 2 ? 111 : 11);
  printf("cover %ld last %d\n", sum, last);
#pragma omp teams distribute parallel for lastprivate(last) num_teams(3) num_threads(2)
  for (i = 0; i < 77; i += 3) last = i;
  printf("last %d\n", last);
}
static int dep(void) {
  int x = 1, y = 0;
#pragma omp parallel num_threads(4)
#pragma omp single
  {
#pragma omp task depend(out: x) shared(x)
    { for (volatile int q = 0; q < 1000000; q++) ; x = 5; }
#pragma omp target map(tofrom: x, y) depend(inout: x) nowait
    { y = x; x++; }
#pragma omp task depend(in: x) shared(x, y)
    y += 100 * x;
#pragma omp taskwait depend(in: x)
  }
  return x * 1000 + y;
}
int main(void) {
  int a[20], i;
  for (i = 0; i < 20; i++) a[i] = i;
  tg(a, 20);
  host_teams();
  printf("dep %d\n", dep());
  return 0;
}
