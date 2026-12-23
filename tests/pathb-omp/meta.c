// metadirective with conditions of the running program, and with the constructs around it.
#include <stdio.h>
#include <omp.h>
static int threads(int n, int big) {
  int t = 0;
#pragma omp metadirective when(user = {condition(n > big)}: parallel num_threads(3) reduction(+ : t)) default(single)
  {
    t += 1;
  }
  return t;
}
static long sum(const int *a, int n, int mode) {
  long s = 0;
  int i, in = 0;
#pragma omp metadirective when(user = {condition(mode == 1)}: parallel for num_threads(4) reduction(+ : s) reduction(max : in)) \
    when(user = {condition(mode == 2)}, device = {kind(host)}: for simd reduction(+ : s)) \
    when(user = {condition(mode == 3)}, device = {kind(gpu)}: error at(execution) message("not here")) \
    otherwise(nothing)
  for (i = 0; i < n; i++) {
    if (omp_in_parallel()) in = 1;
    s += a[i];
  }
  return s * 10 + in;
}
static int nested(int dyn) {
  int r = 0;
#pragma omp parallel num_threads(2) reduction(+ : r)
  {
#pragma omp metadirective when(construct = {parallel}: for reduction(+ : r)) default(parallel for reduction(+ : r) num_threads(8))
    for (int i = 0; i < 6; i++) r += 1;
#pragma omp metadirective when(construct = {target}: barrier) when(construct = {parallel}, user = {condition(dyn)}: single nowait) default(critical)
    r += 100;
  }
#pragma omp metadirective when(construct = {parallel}: for reduction(+ : r)) default(parallel for reduction(+ : r) num_threads(3))
  for (int i = 0; i < 6; i++) r += 10000;
  return r;
}
int main(void) {
  int a[100], i;
  for (i = 0; i < 100; i++) a[i] = i;
  printf("%d %d\n", threads(10, 5), threads(1, 5));
  printf("%ld %ld %ld %ld\n", sum(a, 100, 1), sum(a, 100, 2), sum(a, 100, 3), sum(a, 100, 0));
  printf("%d %d\n", nested(1), nested(0));
  return 0;
}
