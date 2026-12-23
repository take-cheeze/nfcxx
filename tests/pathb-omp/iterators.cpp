#include <cstdio>
#include <deque>
#include <map>
#include <string>
#include <vector>
template <class C> static long sum(const C &c) {
  long s = 0;
#pragma omp parallel for reduction(+ : s)
  for (typename C::const_iterator it = c.begin(); it != c.end(); ++it) s += *it;
#pragma omp parallel for reduction(+ : s) schedule(dynamic, 3)
  for (const auto &x : c) { if (x == 5) continue; s += x; }
  return s;
}
struct S { int a; std::string b; };
int main() {
  std::vector<int> v(100);
#pragma omp parallel for
  for (std::vector<int>::iterator it = v.begin(); it < v.end(); it++) *it = (int)(it - v.begin());
  std::deque<int> d(v.begin(), v.end());
  printf("sums %ld %ld\n", sum(v), sum(d));
  int n = 0, m = 0, k = 0;
#pragma omp parallel for reduction(+ : n)
  for (auto it = v.begin() + 3; it <= v.end() - 2; it += 7) n += *it;
#pragma omp parallel for reduction(+ : m) schedule(static, 2)
  for (auto it = v.end() - 1; it >= v.begin(); it -= 9) m += *it;
#pragma omp parallel for reduction(+ : k)
  for (auto it = v.rbegin(); v.rend() > it; it = it + 10) k += *it;
  printf("steps %d %d %d\n", n, m, k);
  std::vector<S> ss(20);
#pragma omp parallel for
  for (auto &[a, b] : ss) { a = 3; b = "a string that needs memory of its own"; }
  size_t len = 0; int as = 0;
#pragma omp parallel for reduction(+ : len, as)
  for (S x : ss) { len += x.b.size(); as += x.a; }
  printf("bind %zu %d\n", len, as);
  int arr[] = { 3, 1, 4, 1, 5, 9 }, t = 0;
#pragma omp parallel for reduction(+ : t)
  for (int x : arr) t += x;
#pragma omp parallel for reduction(+ : t)
  for (int x : { 10, 20, 30 }) t += x;
#pragma omp parallel for reduction(+ : t)
  for (int x : std::vector<int>(5, 100)) t += x;
  int two[3][2] = { { 1, 2 }, { 3, 4 }, { 5, 6 } };
#pragma omp parallel for reduction(+ : t)
  for (auto &r : two) for (int x : r) t += x;
  printf("arrays %d\n", t);
  std::vector<int>::iterator out;
  int q = 0;
#pragma omp parallel
  {
#pragma omp for reduction(+ : q)
    for (out = v.begin(); out != v.begin() + 10; ++out) q += *out;
#pragma omp for schedule(guided)
    for (auto &x : v) x++;
#pragma omp single
#pragma omp taskloop grainsize(4)
    for (auto it = v.begin(); it != v.end(); ++it) *it *= 2;
  }
  printf("inside %d %ld\n", q, sum(v));
  std::vector<int> none;
  auto f = [&](std::vector<int> &w) {
    int c = 0;
#pragma omp parallel for reduction(+ : c)
    for (auto &x : w) c += x;
    return c;
  };
  printf("lambda %d %d\n", f(none), f(v));
  if (q > 0)
#pragma omp parallel for reduction(+ : q)
    for (auto it = v.begin(); it != v.end(); ++it) q++;
  printf("dep %d\n", q);
  int e = 0;
#pragma omp parallel for reduction(+ : e)
  for (auto p = v.data(); p != v.data() + v.size(); ++p) e += *p;
#pragma omp parallel for reduction(+ : e)
  for (auto x : v) e -= x;
  printf("ptr %d\n", e);
}
