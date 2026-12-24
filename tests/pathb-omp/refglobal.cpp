// clauses that name a reference to a global: inside the construct the reference means the private copy.
#include <cstdio>
#include <omp.h>
static int q, w[4];
struct S { int v; S() : v(1) {} S(const S &o) : v(o.v) {} S &operator=(const S &o) { v = o.v; return *this; } ~S() {} };
static S g;
static int &gq = q;
int main() {
  int &s = q, bad = 0, (&r)[4] = w;
  S &c = g;
  q = 0;
#pragma omp parallel for reduction(+ : s) num_threads(4)
  for (int i = 0; i < 1000; i++) s += i;
  std::printf("%d", q);
#pragma omp parallel for reduction(+ : gq) num_threads(4)
  for (int i = 0; i < 1000; i++) gq++;
  std::printf(" %d", q);
#pragma omp parallel num_threads(4) firstprivate(s, r, c) reduction(+ : bad)
  {
    int t = omp_get_thread_num();
    if (s != 500500 || r[1] != 0 || c.v != 1) bad++;
    s = t; r[1] = t; c.v = t + 5;
#pragma omp barrier
    if (s != t || r[1] != t || c.v != t + 5) bad++;
  }
#pragma omp parallel for lastprivate(s, c) num_threads(3)
  for (int i = 0; i < 9; i++) { s = i; c.v = i * 2; }
  std::printf(" %d %d %d", q, g.v, w[1]);
#pragma omp parallel num_threads(4)
#pragma omp single
#pragma omp taskgroup task_reduction(+ : s, r)
  for (int i = 0; i < 20; i++)
#pragma omp task in_reduction(+ : s, r) firstprivate(c)
  { s += i; r[i % 4] += i; c.v++; }
  std::printf(" %d %d %d %d %d\n", q, w[0], w[3], g.v, bad);
}
