#include <stdio.h>
#include <stdint.h>
#include <omp.h>
#pragma omp declare variant(nope) match(device = {kind(gpu)})
int f(int x) { return x + 1; }
int nope(int x) { return x; }
typedef struct { int n; double *p; } vec;
#pragma omp declare mapper(vec v) map(v, v.p[0:v.n])
int g1;
#pragma omp allocate(g1) allocator(omp_default_mem_alloc)
static char g2, g3;
#pragma omp allocate(g2, g3) align(128) allocator(omp_default_mem_alloc)
#define ON 1
int main(void) {
  int s = 0, i, r, x = 1; double d[3] = { 1, 2, 3 }; vec v = { 3, d }; char big; 
#pragma omp allocate(big) align(256) allocator(omp_large_cap_mem_alloc)
#pragma omp metadirective when(device = {kind(nohost)} : single) when(user = {condition(ON && sizeof(int) == 4)} : parallel for reduction(+ : s)) default(nothing)
  for (i = 0; i < 100; i++) s += i;
  printf("%d %d %d\n", s, (int)((uintptr_t)&big % 256), (int)(((uintptr_t)&g2 | (uintptr_t)&g3) % 128));
#pragma omp parallel num_threads(3)
  {
#pragma omp metadirective when(implementation = {vendor(gnu)} : masked) when(device = {kind(host), arch(nvptx)} : ) default(critical)
    printf("one\n");
  }
#pragma omp metadirective when(implementation = {vendor(llvm)}, device = {kind(host)} : parallel num_threads(4)) otherwise(parallel num_threads(2))
#pragma omp single
  printf("%d\n", omp_get_num_threads());
#pragma omp metadirective when(user = {condition(1)} : parallel num_threads(4)) when(user = {condition(score(5) : 1)} : parallel num_threads(3))
#pragma omp single
  printf("%d\n", omp_get_num_threads());
#pragma omp dispatch
  r = f(4);
#pragma omp dispatch device(0) novariants(1)
  f(r);
#pragma omp assume holds(r > 0)
  r++;
#pragma omp target map(mapper(default), tofrom : v)
  v.p[1] += v.n;
  printf("%d %g\n", r, d[1]);
#pragma omp parallel private(x) allocate(omp_default_mem_alloc : x) allocate(align(128) : s) firstprivate(s) num_threads(2)
  { x = s;
#pragma omp critical
    printf("%d %d\n", x, (int)((uintptr_t)&s % 128)); }
  fflush(stdout);
#pragma omp error at(execution) severity(warning) message("careful")
  return 0;
}
#pragma omp requires atomic_default_mem_order(relaxed)
