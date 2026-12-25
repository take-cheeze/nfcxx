// the directive allocate for objects that are made by code: their memory is there before the constructor, and is given back after the destructor.
#include <string>
#include <vector>
#include <stdio.h>
#include <omp.h>
namespace n1 {
int al(const void *p) { return (unsigned long)p % 256 == 0; }
struct K { K *me; int v; bool q; K(int x = 3, bool q = false) : me(this), v(x), q(q) {} K(const K &o) : me(this), v(o.v + 1), q(o.q) {} ~K() { if (me != this) printf("BAD"); if (!q) printf("~%d ", v); } };
omp_allocator_handle_t h;
void two() { K k; K m = 7;
#pragma omp allocate(k, m) allocator(h)
 printf("%d%d %d%d %d %d | ", k.v, k.me != &k, m.v, m.me == &m, al(&k) && al(&m), 5 * (k.me == &k));
 { K z[2];
#pragma omp allocate(z) allocator(h)
 z[0].q = z[1].q = true; if (!al(z)) printf("BAD"); }
 K last(3, true); (void)last; printf("~3 "); }
void thr(omp_allocator_handle_t g) { try { K a(9);
#pragma omp allocate(a) allocator(g)
 K b(8);
#pragma omp allocate(b) allocator(g)
 printf("x%d ", al(&a) + al(&b)); if (b.v) throw 1; } catch (int) { printf("c | "); } }
K ret(omp_allocator_handle_t g) { K a(11, true);
#pragma omp allocate(a) allocator(g)
 a.v += al(&a) - 1; return a; }
static void t1() { omp_alloctrait_t t[1] = {{omp_atk_alignment, 256}}; h = omp_init_allocator(omp_default_mem_space, 1, t);
 two(); printf("| "); thr(h); { K r = ret(h); printf("r%d %d | L ", r.v, r.me == &r); }
 for (int i = 0; i < 9; i++) { K a(100 + i);
#pragma omp allocate(a) allocator(h)
 if (i == 1) continue; if (i == 2) break; if (!al(&a)) printf("BAD"); }
 printf("e | "); { std::vector<int> v(3, 1);
#pragma omp allocate(v) allocator(h)
 int s = 0;
#pragma omp parallel for reduction(+:s)
 for (int i = 0; i < 3; i++) s += v[i]; if (!al(&v)) printf("BAD"); printf("v%d | G ", s); }
 int c = 0; again: { K a(1);
#pragma omp allocate(a) allocator(h)
 if (c++ == 0) goto again; } printf("| ");
#pragma omp parallel num_threads(2)
 { K a(1, omp_get_thread_num());
#pragma omp allocate(a) allocator(h)
 if (!al(&a)) printf("BAD"); }
 puts(""); omp_destroy_allocator(h); }
}
namespace n3 {
int al(const void *p) { return (unsigned long)p % 256 == 0; }
omp_allocator_handle_t h; template <class T> int g(T x) { std::vector<T> v{x, x, x}; std::string s = std::string("a") + "b"; struct { std::string q; int n; } u{"xy", 2};
#pragma omp allocate(v, s, u) allocator(h)
 printf("%d %s %d %d\n", (int)v.size(), s.c_str(), u.n, al(&v) & al(&s) & al(&u)); return 0; }
static void t3() { omp_alloctrait_t t[1] = {{omp_atk_alignment, 256}}; h = omp_init_allocator(omp_default_mem_space, 1, t); g(1); omp_destroy_allocator(h); }
}
namespace n5 {
struct T { int v; T(int x) : v(x) { if (x < 0) throw x; } ~T() { printf("~%d ", v); } };
struct U { T a, b; std::string s; };
void f(omp_allocator_handle_t h, int k) { try {
 U u{1, k, "a string that is long enough"}; T x[2] = {3, 4}; const T y(5);
#pragma omp allocate(u, x, y) allocator(h)
 throw 7; } catch (int e) { printf("| %d\n", e); } }
static void t5() { omp_allocator_handle_t h = omp_init_allocator(omp_default_mem_space, 0, 0); f(h, 2); omp_destroy_allocator(h); }
}
namespace n7 {
struct P { int v; P(int x) : v(x) {} ~P() {} };
int al(const void *p) { return (unsigned long)p % 256 == 0; }
static void t7() { omp_alloctrait_t t[1] = {{omp_atk_alignment, 256}}; omp_allocator_handle_t h = omp_init_allocator(omp_default_mem_space, 1, t); {
 int a = 1;
#pragma omp allocate(a) allocator(h)
 int b = 2;
#pragma omp allocate(b) allocator(h)
 P q(3); int c;
#pragma omp allocate(c) allocator(h)
 c = 1; printf("%d %d %d\n", al(&a), al(&b), al(&c)); } omp_destroy_allocator(h); }
}
int main() { n1::t1(); n3::t3(); n5::t5(); n7::t7(); }
