// Copies of arrays of variable length of objects of a class; default(private) and a `linear` reference on tasks. A copy adds 1 and an assignment
// 10, and every object that is made is destroyed. gcc 13 stops on `taskloop` and `default` with such an array, so that part is by hand.
#include <atomic>
#include <cstdio>
struct K { int v; static std::atomic<int> live; K(int x = 3) : v(x) { live++; } K(const K &o) : v(o.v + 1) { live++; } K &operator=(const K &o) { v = o.v + 10; return *this; } ~K() { live--; } };
std::atomic<int> K::live;
static void f(int n) { K a[n]; for (int i = 0; i < n; i++) a[i].v = i; int s = 0;
#pragma omp parallel for lastprivate(a) num_threads(2)
 for (int i = 0; i < 6; i++) a[i % n].v = i;
 printf("%d %d\n", a[1].v, a[0].v);
#pragma omp parallel for lastprivate(a) firstprivate(a) num_threads(2)
 for (int i = 0; i < 6; i++) a[n-1].v = i;
 printf("%d %d\n", a[1].v, a[n-1].v);
#pragma omp parallel num_threads(1)
#pragma omp single
#pragma omp taskloop firstprivate(a) lastprivate(a) num_tasks(2)
 for (int i = 0; i < 6; i++) a[n-1].v = i;
 printf("%d %d\n", a[1].v, a[n-1].v);
#pragma omp parallel num_threads(1)
 { K b[n]; b[1].v = 40;
#pragma omp task shared(s)
 s = b[1].v; }
 printf("%d\n", s);
#pragma omp parallel default(firstprivate) shared(s) num_threads(1)
 s = a[1].v;
 printf("%d\n", s);
#pragma omp parallel default(private) shared(s) num_threads(1)
 s = a[1].v;
 printf("%d\n", s);
#pragma omp task default(private) shared(s)
 s = a[1].v;
#pragma omp taskwait
 printf("%d\n", s);
 }
template <class T> static void g(int n) { T a[n][2]; int s = 0; T k;
#pragma omp parallel firstprivate(a) reduction(+:s) num_threads(2)
 s += a[n - 1][1].v;
 printf("%d\n", s);
 T (&r)[n][2] = a;
#pragma omp parallel private(r) reduction(+:s) num_threads(2)
 s += r[n - 1][1].v;
 printf("%d\n", s);
#pragma omp task default(private) shared(s)
 s = k.v;
#pragma omp taskwait
 printf("%d\n", s); }
#pragma omp declare reduction(+ : K : omp_out.v += omp_in.v) initializer(omp_priv = K(0))
static void h(int n) {
  K a[n];
  int s = 0, &r = s;
#pragma omp parallel for reduction(+ : a) num_threads(2)
  for (int i = 0; i < 9; i++) a[i % 2].v += i;
#pragma omp taskloop simd linear(r : 2)
  for (int i = 0; i < 9; i++) r += 2;
  printf("%d %d %d\n", a[0].v, a[1].v, s);
}
int main() {
  f(4);
  g<K>(4);
  h(3);
  printf("%d\n", (int)K::live);
}
