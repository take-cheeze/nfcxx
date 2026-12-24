// allocate clauses with allocators of the program's: the private copies are libgomp's memory, with the traits of the allocator.
#include <stdio.h>
#include <stdint.h>
#include <omp.h>
struct P { double x[6]; int n; };
static omp_allocator_handle_t pick(omp_allocator_handle_t a) { return a; }
int main(void) {
  omp_alloctrait_t tr[2] = { { omp_atk_alignment, 128 }, { omp_atk_fallback, omp_atv_abort_fb } };
  omp_allocator_handle_t al = omp_init_allocator(omp_default_mem_space, 2, tr), plain = omp_init_allocator(omp_default_mem_space, 0, NULL);
  int x = 5, sum = 0, last = -1, bad = 0, i, a[40];
  struct P p = { { 1, 2, 3, 4, 5, 6 }, 7 };
  double d = 0;
#pragma omp parallel num_threads(4) private(x) firstprivate(p) reduction(+ : sum) allocate(al : x, p) allocate(allocator(plain), align(64) : sum) reduction(+ : bad)
  {
    if (((uintptr_t)&x & 127) != 0 || ((uintptr_t)&p & 127) != 0 || ((uintptr_t)&sum & 63) != 0) bad++;
    x = omp_get_thread_num();
    p.n += x;
    sum += p.n + (int)p.x[5];
  }
#pragma omp parallel for num_threads(3) lastprivate(last) firstprivate(a) reduction(+ : d) allocate(pick(al) : last, d, a) reduction(+ : bad)
  for (i = 0; i < 40; i++) {
    if (((uintptr_t)&last & 127) != 0 || ((uintptr_t)&d & 127) != 0 || ((uintptr_t)a & 127) != 0) bad++;
    a[i] = i;
    last = i * 3;
    d += a[i] * 0.5;
  }
#pragma omp parallel num_threads(2)
#pragma omp sections private(x) allocate(allocator(al) : x)
  {
    { x = 1; if (((uintptr_t)&x & 127) != 0) {
#pragma omp atomic
        bad++;
      } }
#pragma omp section
    { x = 2; if (((uintptr_t)&x & 127) != 0) {
#pragma omp atomic
        bad++;
      } }
  }
  omp_destroy_allocator(al);
  omp_destroy_allocator(plain);
  printf("%d %d %g %d %d\n", sum, last, d, bad, p.n);
  return 0;
}
