// begin declare variant around explicit specializations.
#include <cstdio>
struct P { int a, b; };
namespace n {
template <class T, int N> T f(T x) { return x; }
template <> int f<int, (3 > 2)>(int x) { return x + 1; }
template <> P f<P, 4>(P x);
template <class T> const T &pick(const T &a, const T &b) { return a < b ? a : b; }
template <> inline const int &pick(const int &a, const int &b) { return a; }
#pragma omp begin declare variant match(construct={parallel})
template <> int f<int, (3 > 2)>(int x) { return x + 1000; }
template <> P f<P, 4>(P x) { return {x.b, x.a}; }
template <> inline const int &pick(const int &a, const int &b) { return b; }
template <class T, int N> T f(T x) { return x + N; }
#pragma omp end declare variant
template <> P f<P, 4>(P x) { return x; }
}
int main() { 
  printf("%d %d %d\n", n::f<int, 1>(1), n::f<P, 4>(P{1, 2}).a, n::pick(4, 5));
#pragma omp parallel num_threads(1)
  printf("%d %d %d %d\n", n::f<int, 1>(1), n::f<P, 4>(P{1, 2}).a, n::pick(4, 5), n::f<int, 7>(1)); }
