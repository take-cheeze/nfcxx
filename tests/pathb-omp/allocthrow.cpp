// The memory of the directive allocate is given back when an exception ends the scope: of a variable without a destructor, and of an object whose constructor throws.
#include <cstdio>
#include <omp.h>
struct S { int v[16]; S(int k) { if (k == 0) throw 1; v[3] = k; } ~S() { v[3] = -1; } };
struct T { int v; ~T() {} };
static void t(int k) { if (k) throw k; }
static int plain(int k, omp_allocator_handle_t h) { double a[100]; int b;
#pragma omp allocate(a, b) allocator(h)
 a[3] = k; b = k; t(k); return (int)a[3] + b; }
static int object(int k, omp_allocator_handle_t h) { T o{2}; S s(k), u(k - 1);
#pragma omp allocate(s, u) allocator(h) align(64)
 t(k == 2); return s.v[3] + u.v[3] + o.v; }
static int array(int k, omp_allocator_handle_t h) { S s[3] = {4, 5, k};
#pragma omp allocate(s) allocator(h)
 return s[1].v[3] + s[2].v[3]; }
static int vla(int k, int n, omp_allocator_handle_t h) { T z{1}; int a[n];
#pragma omp allocate(a) allocator(h)
 a[n - 1] = k; t(k == 1); return a[n - 1] + z.v; }
int main() {
  omp_alloctrait_t tr[] = {{omp_atk_pool_size, 1 << 14}, {omp_atk_fallback, omp_atv_abort_fb}};
  omp_allocator_handle_t h = omp_init_allocator(omp_default_mem_space, 2, tr);
  int sum = 0, caught = 0;
  for (int i = 0; i < 3000; i++) {
    int k = i % 4;
    try { sum += plain(k, h); } catch (int) { caught++; }
    try { sum += object(k, h); } catch (int) { caught++; }
    try { sum += array(k, h); } catch (int) { caught++; }
    try { sum += vla(k, 20 + i % 7, h); } catch (int) { caught++; }
  }
  printf("%d %d\n", sum, caught); omp_destroy_allocator(h); }
