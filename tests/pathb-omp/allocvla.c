// allocate: arrays of variable length and sections; without an allocator the program's default one gives the memory
#include <omp.h>
#include <stdint.h>
#include <stdio.h>
#define AL(p, n) (((uintptr_t)(p) & ((n) - 1)) == 0)
static void f(int n, omp_allocator_handle_t h)
{
  int v[n], w[n], x = 3, i, ok = 0, q[4] = {0, 0, 0, 0}, s = 0;
  for (i = 0; i < n; i++) { v[i] = i; w[i] = 2 * i; }
#pragma omp parallel firstprivate(v, w, x) allocate(allocator(h): v) allocate(align(128): w) allocate(x) reduction(+: ok, s) num_threads(4)
  {
    v[1] += omp_get_thread_num();
    ok += AL(v, 64) && AL(w, 128) && AL(&x, 64);
    s += v[n - 1] + w[n - 1] + x;
  }
  printf("%d %d\n", ok, s);
  ok = 0;
#pragma omp parallel for reduction(+: q[1:2]) allocate(align(256), allocator(h): q) reduction(+: ok) num_threads(4)
  for (i = 0; i < 40; i++) { q[1] += i; q[2] += 2; ok += AL(&q[1], 256); }
  printf("%d %d\n", q[1], q[2]);
#pragma omp parallel num_threads(2)
#pragma omp single
#pragma omp task firstprivate(v) allocate(h: v) shared(ok)
  ok = v[2] == 2 && v[n - 1] == n - 1;
  printf("%d\n", ok);
}
int main(void)
{
  omp_alloctrait_t t[1] = {{omp_atk_alignment, 64}};
  omp_allocator_handle_t h = omp_init_allocator(omp_default_mem_space, 1, t);
  omp_set_default_allocator(h);
  f(33, h);
  omp_destroy_allocator(h);
  return 0;
}
