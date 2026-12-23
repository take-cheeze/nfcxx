// begin metadirective, isa selectors, adjust_args, and which call a dispatch construct is about.
#include <stdio.h>
#include <omp.h>
static int team(int par) {
  int n = 0, m = 0;
#pragma omp begin metadirective when(user = {condition(par)}: parallel num_threads(3) reduction(+ : n, m)) otherwise(nothing)
  n += 1;
  if (omp_in_parallel()) m += 10;
  else m = -1;
#pragma omp end metadirective
  return n * 100 + m;
}
static int loop(void) {
  int s = 0, i;
#pragma omp begin metadirective when(implementation = {vendor(gnu)}: parallel for reduction(+ : s)) default(error)
  for (i = 0; i < 10; i++) s += i;
#pragma omp end metadirective
#pragma omp begin metadirective when(device = {kind(gpu)}: parallel) default()
  { s += 1000; }
#pragma omp end metadirective
  return s;
}
static int with_sse2(int x) { return x + 1; }
static int with_512(int x) { return x + 2; }
#pragma omp declare variant(with_sse2) match(device = {isa("sse2")})
#pragma omp declare variant(with_512) match(device = {isa("avx512f")}, user = {condition(1)})
static int isa(int x) { return x; }
static int sent(int *p, int n) { return *p + n + 100; }
#pragma omp declare variant(sent) match(construct = {dispatch}) adjust_args(need_device_ptr : p) adjust_args(nothing : n)
static int send(int *p, int n) { return *p + n; }
int main(void) {
  int x = 4, r[5];
  printf("%d %d %d\n", team(1), team(0), loop());
#if defined(__SSE2__) && !defined(__AVX512F__)
  printf("%d\n", isa(1));
#else
  (void)isa; printf("2\n");
#endif
  r[0] = send(&x, 1);
#pragma omp dispatch
  r[1] = send(&x, send(&x, 1));        /* the argument is no call of the construct's */
#pragma omp dispatch novariants(1)
  r[2] = send(&x, 1);
#pragma omp dispatch nocontext(1)
  r[3] = send(&x, 1);
#pragma omp dispatch novariants(0) nocontext(0)
  r[4] = send(&x, 1);
  printf("%d %d %d %d %d\n", r[0], r[1], r[2], r[3], r[4]);
  return 0;
}
