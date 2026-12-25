// What the program finds out: novariants and nocontext, a metadirective at the end of a block, the memory of an allocator, constants for `align`. By hand
#include <cstdio>
#include <vector>
#include <omp.h>
namespace novar {
int g(int x) { return x + 9; }
#pragma omp declare variant(g) match(construct={dispatch})
int f(int x) { return x; }
static void run(int argc, char **) { int r, q; bool b = argc > 5;
#pragma omp dispatch novariants(b)
 r = f(1);
#pragma omp dispatch novariants(!b)
 q = f(1);
 printf("%d %d\n", r, q); }
}
namespace nocon {
int g(int x) { return x + 9; }
#pragma omp declare variant(g) match(construct={dispatch})
int f(int x) { return x; }
static void run(int argc, char **) { int r, q;
#pragma omp dispatch nocontext(argc == 1)
 r = f(1);
#pragma omp dispatch nocontext(argc > 1)
 q = f(1);
 printf("%d %d\n", r, q); }
}
namespace noctx2 {
int g(int x) { return x + 9; }
#pragma omp declare variant(g) match(construct={dispatch})
int f(int x) { return x; }
static void run(int c, char **) { int r[4]; bool t = c == 1;
#pragma omp dispatch novariants(!t) nocontext(!t)
 r[0] = f(1);
#pragma omp dispatch novariants(t) nocontext(!t)
 r[1] = f(1);
#pragma omp dispatch novariants(!t) nocontext(t)
 r[2] = f(1);
#pragma omp dispatch novariants(c > 1) device(0)
 r[3] = f(1);
 printf("%d %d %d %d\n", r[0], r[1], r[2], r[3]); }
}
namespace mdnostmt {
static void run(int c, char **) {
#pragma omp parallel num_threads(2)
 {
#pragma omp metadirective when(user={condition(c > 0)}: barrier) otherwise(nothing)
 }
 puts("ok"); }
}
namespace x4 {
struct A { int n; int run(int c) { int s = 0, e = 0;
#pragma omp teams distribute collapse(2) reduction(+:s)
 for (int i = 0; i < 3; i++) { int k = 1; for (int j = 0; j < n; j++) s += k; }
 [&] {
#pragma omp parallel num_threads(2) reduction(+:e)
 {
#pragma omp metadirective when(user={condition(c > 5)}: single) otherwise(masked)
  { e += 4; }
#pragma omp metadirective when(user={condition(c > 0)}: barrier) otherwise(taskwait)
 } }();
 printf("%d %d | ", s, e); return 6; } };
static void run(int c, char **) { printf("%d\n", A{4}.run(c)); }
}
namespace allocint {
static void run() { omp_alloctrait_t t[1] = {{omp_atk_alignment, 256}}; omp_allocator_handle_t h = omp_init_allocator(omp_default_mem_space, 1, t); {
 int k = 7;
#pragma omp allocate(k) allocator(h)
 printf("%d %d\n", k, (int)((unsigned long)&k % 256)); }
 omp_destroy_allocator(h); }
}
namespace allocvla {
static void run() { int n = 5; omp_alloctrait_t t[1] = {{omp_atk_alignment, 256}}; omp_allocator_handle_t h = omp_init_allocator(omp_default_mem_space, 1, t); {
 int k[n];
#pragma omp allocate(k) allocator(h)
 printf("%d %d\n", (int)((unsigned long)&k % 256), (int)(sizeof k / 4)); }
 omp_destroy_allocator(h); }
}
namespace allocv2 {
static void run() { omp_alloctrait_t t[1] = {{omp_atk_alignment, 128}}; omp_allocator_handle_t h = omp_init_allocator(omp_default_mem_space, 1, t); { int bad = 0, s = 0;
 for (int n = 1; n < 5; n++) { double k[n][2];
#pragma omp allocate(k) allocator(h)
 bad += (unsigned long)k % 128 != 0; for (int i = 0; i < n; i++) k[i][1] = 1; for (int i = 0; i < n; i++) s += k[i][1]; }
 printf("%d %d\n", s, bad); }
 omp_destroy_allocator(h); }
}
namespace allocns {
static int n;
#pragma omp allocate(n) align(sizeof(long) * 8)
static void run() { printf("%d\n", (int)((long)&n % 64)); }
}
namespace y2 {
enum { N = 128 }; template <int M> struct Q { static int z; }; static int a, b;
#pragma omp allocate(a, b) align(N / 2) allocator(omp_default_mem_alloc)
namespace m { constexpr int A = 256; int c;
#pragma omp allocate(c) align(A)
}
static void run() { printf("%d %d\n", (int)((long)&a % 64 + (long)&b % 64), (int)((long)&m::c % 256)); }
}
namespace y3 {
namespace m { static int t = 5, c;
#pragma omp allocate(c) allocator(omp_default_mem_alloc)
}
namespace q { static int t = 5;
#pragma omp threadprivate(t)
}
static void run() { int s = 0;
#pragma omp parallel num_threads(2) reduction(+:s)
 { if (omp_get_thread_num()) q::t = 9; s += q::t; }
 printf("%d %d\n", s, q::t); }
}
int main(int c, char **v) {
  novar::run(c, v);
  nocon::run(c, v);
  noctx2::run(c, v);
  mdnostmt::run(c, v);
  x4::run(c, v);
  allocint::run();
  allocvla::run();
  allocv2::run();
  allocns::run();
  y2::run();
  y3::run();
}
