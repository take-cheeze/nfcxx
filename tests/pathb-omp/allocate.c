// the directive allocate with an allocator of the program's: variables in its memory, given back on every way out of their scope.
#include <stdint.h>
#include <stdio.h>
#include <omp.h>
struct P { int x, y; double d[4]; };
static int off;
static int one(int n, omp_allocator_handle_t al) {
  int x = n, a[10];
  struct P p = { 1, 2, { 3 } };
#pragma omp allocate(x, a) allocator(al)
#pragma omp allocate(p) allocator(al) align(512)
  off += ((uintptr_t)&x & 255) != 0;
  off += ((uintptr_t)a & 255) != 0;
  off += ((uintptr_t)&p & 511) != 0;
  a[3] = x;
  if (n == 2) return -x;
  if (n == 3) goto out;
#pragma omp parallel num_threads(2)
#pragma omp atomic
  x++;
  p.y += x + a[3];
again:
  if (p.y < 20) { p.y++; goto again; }
out:
  return p.x * 100 + p.y;
}
int main(void) {
  omp_alloctrait_t tr[3] = { { omp_atk_alignment, 256 }, { omp_atk_pool_size, 16384 }, { omp_atk_fallback, omp_atv_null_fb } };
  omp_allocator_handle_t al = omp_init_allocator(omp_default_mem_space, 3, tr);
  int i, s = 0;
  printf("%d %d %d\n", one(5, al), one(2, al), one(3, al));
  for (i = 0; i < 2000; i++) {      /* more than the pool holds, if it were not given back */
    int v = i;
    char big[3000];
#pragma omp allocate(v, big) allocator(al)
    big[2999] = 1;
    if (i % 3 == 0) continue;
    if (i == 1900) break;
    s += v % 7 + big[2999] + one(i % 5, al) % 2;
  }
  printf("%d %d\n", s, off);
  omp_destroy_allocator(al);
  return 0;
}
