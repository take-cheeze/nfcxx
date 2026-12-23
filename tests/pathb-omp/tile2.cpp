#include <cstdio>
#include <vector>
template <int N, class T> T sum(const std::vector<T> &v) { T s = 0;
#pragma omp parallel for reduction(+ : s)
#pragma omp unroll partial(N)
  for (auto x : v) s += x;
#pragma omp tile sizes(N, 2)
  for (auto i = v.begin(); i != v.end(); ++i) for (int j = 0; j < 3; ++j) s += *i * j;
  return s; }
int main() { std::vector<long> v; for (int i = 0; i < 37; i++) v.push_back(i); printf("%ld %ld\n", sum<3>(v), sum<5>(v)); }
