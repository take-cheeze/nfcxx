#include <cstdio>
#include <deque>
#include <string>
#include <vector>
template <class C, int N> long tc(C &a, C &b) { long s = 0;
#pragma omp parallel for collapse(2) reduction(+ : s) schedule(dynamic, 3)
  for (typename C::iterator i = a.begin(); i != a.end(); ++i)
    for (typename C::iterator j = b.end() - 1; j >= b.begin(); j -= 2) s += *i * 7 + *j;
  return s; }
int main() {
  std::vector<int> v(5), w(9); std::deque<int> d(7); int s = 0; long c = 0;
  for (int i = 0; i < 9; i++) { w[i] = i * i; if (i < 5) v[i] = i; if (i < 7) d[i] = 3 * i; }
#pragma omp parallel for collapse(2) reduction(+ : s)
  for (auto x : v) for (auto y : w) s += x * y;
  printf("%d\n", s); s = 0;
#pragma omp parallel for collapse(3) reduction(+ : s, c)
  for (int k = 1; k < 4; k++) { for (const auto &x : d) { for (auto it = w.begin(); it < w.end(); it += 2) { if (*it == 16) continue; s += k * x + *it; c++; } } }
  printf("%d %ld\n", s, c); s = 0;
#pragma omp parallel for collapse(2) reduction(+ : s)
  for (auto it = v.begin(); it != v.end(); it++) for (int j = 0; j < 3; j++) s += *it * j;
  printf("%d\n", s); s = 0;
#pragma omp parallel for collapse(2) reduction(+ : s)
  for (int i = 0; i < 4; i++) { for (int j = 0; j < 3; j++) { s += i * j; } }
  printf("%d %ld %ld\n", s, tc<std::vector<int>, 2>(v, w), tc<std::deque<int>, 2>(d, d)); s = 0;
  std::vector<int>::iterator it; std::deque<int>::iterator di;
#pragma omp parallel for lastprivate(it) reduction(+ : s)
  for (it = v.begin(); it != v.end(); ++it) s += *it;
  printf("%d %d\n", s, it == v.end()); s = 0;
#pragma omp parallel for collapse(2) lastprivate(it, di) reduction(+ : s)
  for (it = v.begin(); it < v.end(); it += 2) for (di = d.begin(); di <= d.end() - 1; di += 3) { if (*di == 0) continue; s += *it * *di; }
  printf("%d %d %d\n", s, (int)(it - v.begin()), (int)(di - d.begin())); s = 0;
#pragma omp parallel
#pragma omp single
#pragma omp taskloop collapse(2) reduction(+ : s)
  for (auto x : v) for (auto y : w) s += x * y;
  printf("%d\n", s);
  std::vector<std::string> n = { "a", "bc" }; std::vector<int> len(4);
#pragma omp parallel for collapse(2)
  for (int i = 0; i < 2; i++) for (auto &x : n) len[i * 2 + (&x - &n[0])] = x.size() + i;
  printf("%d %d %d %d\n", len[0], len[1], len[2], len[3]);
}
