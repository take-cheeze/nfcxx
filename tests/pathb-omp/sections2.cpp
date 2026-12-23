#include <cstdio>
#include <string>
#include <vector>
struct Q { int v; Q() : v(0) {} Q(const Q &o) : v(o.v) {} ~Q() { v = -9; } Q &operator+=(const Q &o) { v += o.v; return *this; } };
#pragma omp declare reduction(+ : Q : omp_out += omp_in)
#pragma omp declare reduction(app : std::vector<int> : omp_out.insert(omp_out.end(), omp_in.begin(), omp_in.end()))
template <class T, int N> T sum(T (&r)[N], T *&q, int n) { T s = T();
#pragma omp parallel for reduction(+ : r[0:N], q[1:n])
  for (int i = 0; i < 50; i++) { r[i % N] += T(i); q[1 + i % n] += T(1); }
  for (T &x : r) s += x; for (int i = 0; i < n + 2; i++) s += q[i]; return s; }
struct M { int h[8]; int *p; void run() {
#pragma omp parallel for reduction(+ : h[2:4]) reduction(+ : p[0:3])
  for (int i = 0; i < 40; i++) { h[2 + i % 4] += i; p[i % 3]++; }
  printf("%d %d %d %d %d %d\n", h[2], h[5], h[6], p[0], p[1], p[2]); } };
int main() {
  int a[5] = { 1, 2, 3, 4, 5 }; int b[9] = {}; int *q = b; double c[2] = {}, d[4] = {}, *e = d;
  printf("%d %g\n", sum(a, q, 7), sum(c, e, 2));
  M m = {}; int t[3] = {}; m.p = t; m.run();
  Q x[4]; std::vector<int> v[3]; std::vector<int> w(6);
#pragma omp parallel for reduction(+ : x[1:2]) reduction(app : v[0:3])
  for (int i = 0; i < 30; i++) { x[1 + (i & 1)].v += i; v[i % 3].push_back(i); }
  printf("%d %d %d %d %zu %zu %zu\n", x[0].v, x[1].v, x[2].v, x[3].v, v[0].size(), v[1].size(), v[2].size());
  auto f = [&, q]() {
#pragma omp parallel for reduction(+ : a[0:2], q[0:2])
    for (int i = 0; i < 10; i++) { a[i & 1]++; q[i & 1] += 2; } };
  f(); printf("%d %d %d %d\n", a[0], a[1], b[0], b[1]);
}
