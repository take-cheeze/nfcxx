// iterations and iterators beyond the simple forms
#include <cstdio>
#include <list>
#include <vector>
int main() { std::vector<int> v(6, 1), w(4, 2); int s = 0, n = 0;
#pragma omp parallel for collapse(2) reduction(+ : s)
  for (auto x : v) for (auto y : w) s += x + y;
#pragma omp parallel num_threads(3)
#pragma omp for collapse(2) schedule(static, 2) nowait
  for (auto i = v.rbegin(); i != v.rend(); ++i)
    for (auto j = w.begin(); j != w.end(); ++j)
#pragma omp atomic
      n += *i * *j;
#pragma omp parallel for reduction(+ : s)
  for (int i = 0; i < 3; i++) {
    int t = 0;

    for (auto x : v) for (int k = 0; k < 5; ++k) t += x * k;
    s += t; }
  std::vector<int> e;
#pragma omp parallel for collapse(2) reduction(+ : s)
  for (auto x : v) for (auto y : e) s += x + y;
  std::vector<int>::iterator it = v.begin();
#pragma omp parallel for lastprivate(it)
  for (it = e.begin(); it < e.end(); ++it) ;
#pragma omp distribute parallel for collapse(2) reduction(+ : s)
  for (int i = 0; i < 3; i++) for (auto x : w) s += x * i;
#pragma omp target teams distribute parallel for collapse(2) map(tofrom : s) reduction(+ : s)
  for (int i = 0; i < 3; i++) for (auto x : w) s += x * i;
#pragma omp parallel for collapse(2) reduction(+ : s)
  for (int i = 0; i < 4; i++)
    for (int j = 0; j < 5; j++)
      for (auto x : w) s += x * i + j;
  printf("%d %d\n", s, n); }
