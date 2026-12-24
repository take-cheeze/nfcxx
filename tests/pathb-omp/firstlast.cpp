// firstprivate and lastprivate of one variable, as a member too; global arrays; a pointer that is gone when the task runs.
#include <cstdio>
#include <omp.h>
#include <unistd.h>
struct S {
  int v;
  explicit S(int x) : v(x) {}      // no default constructor: the copy is made from the original
  S(const S &o) : v(o.v) {}
  S &operator=(const S &o) { v = o.v; return *this; }
  ~S() { v = -1; }
};
struct A { int a, &b; explicit A(int &r) : a(1), b(r) {} int run(); };
int A::run() {
  int bad = 0;
#pragma omp parallel num_threads(3)
#pragma omp single
#pragma omp taskloop firstprivate(a, b) lastprivate(a, b) reduction(+ : bad)
  for (int i = 0; i < 30; i++) {
    if (a != 1 && a != 100 + i - 1) bad++;
    a = 100 + i;
    b = 200 + i;
  }
  return bad;
}
static int g[4] = { 1, 2, 3, 4 };
static struct { int x, y[3]; } h = { 5, { 6, 7, 8 } };
static void add(int *&p, int n) {
#pragma omp task in_reduction(+ : p[0 : 2]) firstprivate(n)
  { usleep(500); p[0] += n; p[1] += 2 * n; }
}
int main() {
  int b = 2, bad = 0, r[2] = { 0, 0 };
  S s(10);
  A a(b);
#pragma omp parallel for firstprivate(s) lastprivate(s) num_threads(4)
  for (int i = 0; i < 8; i++) s.v += i;
  bad += a.run();
  std::printf("%d %d %d", s.v, a.a, b);
#pragma omp parallel num_threads(4) firstprivate(g, h) reduction(+ : bad)
  {
    int t = omp_get_thread_num(), *p = &g[2], *q = &h.y[1];
    bad += *p != 3 || *q != 7;
    *p = t;
    *q = t + 1;
#pragma omp barrier
    bad += g[2] != t || h.y[1] != t + 1;
  }
  std::printf(" %d %d", g[2], h.y[1]);
#pragma omp parallel num_threads(4)
#pragma omp single
#pragma omp taskgroup task_reduction(+ : r)
  for (int i = 0; i < 20; i++) { int *mine = r; add(mine, i); }
  std::printf(" %d %d %d\n", r[0], r[1], bad);
}
