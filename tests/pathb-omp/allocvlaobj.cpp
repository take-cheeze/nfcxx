// allocate with an allocator of the program's for arrays of variable length of objects: made, destroyed, and given back once.
#include <atomic>
#include <cstdio>
#include <omp.h>
struct S { int v; S() : v(3) { if (n == boom) throw 7; ++n; } S(const S &o) : v(o.v) { ++n; } ~S() { --n; } static std::atomic<int> n; static int boom; };
std::atomic<int> S::n{0}; int S::boom = -1;
static int sum(int k, omp_allocator_handle_t h, int how) {
  int s = 0;
  for (int t = 0; t < 3; t++) {
    S a[k], b[k + 1][2];
#pragma omp allocate(a, b) allocator(h) align(64)
    for (int i = 0; i < k; i++) { a[i].v += i; s += a[i].v + b[i + 1][1].v; }
    s += (int)((unsigned long)&a[0] % 64);
    if (how == 1 && t == 1) return s;
    if (how == 2 && t == 1) throw s;
    if (how == 3) continue;
    if (how == 4) break;
#pragma omp parallel for firstprivate(a) reduction(+ : s) num_threads(3)
    for (int i = 0; i < k; i++) s += a[i].v;
  }
  return s; }
int main() {
  omp_alloctrait_t t[] = {{omp_atk_pool_size, 1 << 16}, {omp_atk_fallback, omp_atv_abort_fb}};
  omp_allocator_handle_t h = omp_init_allocator(omp_default_mem_space, 2, t);
  for (int how = 0; how < 5; how++) {
    try { printf("%d", sum(4, h, how)); } catch (int x) { printf("caught %d", x); }
    printf(" left %d\n", (int)S::n); }
  for (int j = 0; j < 2000; j++) {      // the pool is used up when something is not given back
    S::boom = j % 17;
    try { sum(4, h, j % 5); } catch (int) {} }
  printf("left %d\n", (int)S::n);
  omp_destroy_allocator(h); }
