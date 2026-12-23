#include <cstdio>
#include <string>
#include <vector>
template <class T, int N> struct Acc {
  struct Box { T v[N]; Box() { for (T &x : v) x = T(); } Box &operator+=(const Box &o) { for (int i = 0; i < N; i++) v[i] += o.v[i]; return *this; } };
#pragma omp declare reduction(sum : Box : omp_out += omp_in)
#pragma omp declare reduction(app : std::vector<T> : omp_out.insert(omp_out.end(), omp_in.begin(), omp_in.end()))
  Box b;
  T run() { Box l; std::vector<T> v;
#pragma omp parallel for reduction(sum : l) reduction(app : v)
    for (int i = 0; i < 20; i++) { l.v[i % N] += T(i); v.push_back(T(i)); }
    b += l; T s = T(); for (T &x : b.v) s += x; for (T &x : v) s += x; return s; }
};
template <class T> long g(int n) {
  std::vector<T> v; long s = 0;
#pragma omp declare reduction(app : std::vector<T> : omp_out.insert(omp_out.end(), omp_in.begin(), omp_in.end()))
#pragma omp parallel for reduction(app : v)
  for (int i = 0; i < n; i++) v.push_back(T(i));
  auto f = [&] {
#pragma omp declare reduction(mx : long : omp_out = omp_out > omp_in ? omp_out : omp_in) initializer(omp_priv = -1000)
#pragma omp parallel for reduction(mx : s)
    for (int i = 0; i < n; i++) s = i * 3 > s ? i * 3 : s; };
  f(); return v.size() * 1000 + s; }
int main() { Acc<int, 3> a; Acc<long, 5> c; printf("%d %ld %ld %ld\n", a.run(), c.run(), g<int>(30), g<char>(50)); }
