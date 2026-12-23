#include <cstdio>
#include <string>
struct V { double x; V() : x(0) {} };
#pragma omp declare reduction(+ : V : omp_out.x += omp_in.x)
static double a() { V v;
#pragma omp parallel for reduction(+ : v)
  for (int i = 0; i < 10; i++) v.x += i;
  return v.x; }
static int b() { int v = 0;
#pragma omp parallel for reduction(+ : v)
  for (int i = 0; i < 10; i++) v += i;
  return v; }
static int c() { int r = 0;
  { V v;
#pragma omp parallel for reduction(+ : v)
    for (int i = 0; i < 10; i++) v.x += i;
    r += (int)v.x; }
  { long v = 0;
#pragma omp parallel for reduction(+ : v)
    for (int i = 0; i < 10; i++) v += i;
    r += (int)v; }
  { std::string n = "abc"; int m = 0;
#pragma omp parallel num_threads(n.size()) reduction(+ : m)
    m++;
    r += m; }
  { int n = 2, m = 0;
#pragma omp parallel num_threads(n) reduction(+ : m) firstprivate(n)
    m += n;
    r += m; }
  return r; }
int main() { printf("%g %d %d\n", a(), b(), c()); }
