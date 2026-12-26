// begin declare variant around function templates whose parameters do not tell the arguments, and members of a class template.
#include <cstdio>
template <int N> int f(int x) { return x; }
template <class T, class U = long> U g(T x) { return (U)x; }
template <class T> T h(T x) { return x; }
template <class T> T h(T *x) { return *x; }
template <int N, class... A> int k(A... a) { return (int)sizeof...(A); }
struct M { template <int N> int m() { return 0; } template <int N, class T> static int s(T) { return 0; } };
template <class T> struct Q { template <int N> int m() { return 0; }
#pragma omp begin declare variant match(implementation={vendor(gnu)})
  template <int N> int m() { return N * (int)sizeof(T); }
#pragma omp end declare variant
};
#pragma omp begin declare variant match(implementation={vendor(gnu)})
template <int N> int f(int x) { return x + N; }
template <class T, class U = long> U g(T x) { return (U)x + (U)sizeof(U); }
template <class T> T h(T *x) { return *x + 100; }
template <int N, class... A> int k(A... a) { return N; }
#pragma omp end declare variant
int main() { int v = 3; M m;
  printf("%d %d %ld %d\n", f<4>(1), f<5>(1), g(1), g<int, int>(1));
  printf("%d %d %d\n", h(3), h(&v), k<9>(1, 2L));
  printf("%d %d %d\n", m.m<3>(), M::s<3>(1), Q<short>().m<3>()); }
