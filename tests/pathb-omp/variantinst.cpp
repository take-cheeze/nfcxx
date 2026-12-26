// `declare variant` before an explicit instantiation: that instance has the variant, also for the calls before the line, and the names are looked up
// there, in the scope of the function.
#include <cstdio>
namespace n {
template <int N> int f(int x) { return N + x; }
template <class T> T g(T x) { return x; }
template <int N> struct Q {
  template <class T> int k(T x) { return x; }
  template <class T> int kv(T x) { return x + 40 + N; }
  static int s(int);
  static int sv(int x) { return x + 90; }
  int m(int x) { return x + N; }
  int mv(int x) { return x + 70; }
};
template <int N> int Q<N>::s(int) { return 1; }
}
int before() { return n::f<1>(0); }
namespace n {      // not known where the templates are
template <class T> T gv(T x) { return x + 50; }
template <int N> int fv(int x) { return 200 + N + x; }
int v1(int x) { return 100 + x; }
}
int v1(int x) { return 1000 + x; }
enum { on = 1, N = 0 };
#pragma omp declare variant(v1) match(user={condition(on)})
#pragma omp declare variant(fv<6>) match(construct={parallel})
template int n::f<1>(int);
#pragma omp declare variant(::v1) match(implementation={vendor(gnu)})
template int n::f<2>(int);
#pragma omp declare variant(v1) match(user={condition(N)})
template int n::f<3>(int);
#pragma omp declare variant(gv) match(user={condition(on)})
template long n::g<long>(long);
#pragma omp declare variant(kv<int>) match(user={condition(on)})
template int n::Q<2>::k<int>(int);
#pragma omp declare variant(sv) match(user={condition(on)})
template int n::Q<2>::s(int);
#pragma omp declare variant(mv) match(user={condition(on)})
template int n::Q<2>::m(int);
namespace n {
#pragma omp declare variant(v1) match(user={condition(on)})
extern template int f<4>(int);
template int f<4>(int);
}
int main() {
  n::Q<2> q;
  n::Q<3> r;
  int (*p)(int) = n::f<1>;
  printf("%d %d %d %d %d %d %d\n", before(), n::f<1>(0), n::f<2>(0), n::f<3>(0), n::f<4>(0), n::f<5>(0), p(0));
#pragma omp parallel num_threads(1)
  printf("%d %d\n", n::f<1>(0), n::f<2>(0));
  printf("%ld %d\n", n::g(1L), n::g(1));
  printf("%d %d %d %d\n", q.k(0), q.k(0L), q.s(0), q.m(0));
  printf("%d %d %d\n", r.k(0), r.s(0), r.m(0));
}
