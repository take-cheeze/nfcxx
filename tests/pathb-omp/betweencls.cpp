// begin declare variant in class templates, their nested classes and partial specializations.
#include <cstdio>
#include <omp.h>
#define VARIANT _Pragma("omp begin declare variant match(implementation={vendor(gnu)})")
#define END _Pragma("omp end declare variant")
namespace n {
template <class T, int N = 2> struct C {
  T v;
  T f(T x) const { return x + v; }
  T f(T x, T y) const { return x + y; }
  T only(T x);
  T operator()(T x) { return x; }
  T operator+(T x) { return x; }
  template <class U> U t(U x) { return x; }
  VARIANT
  T f(T x) const { return x * v * N; }
  T f(T x, T y) const { return x - y; }
  T operator()(T x) { return x + 40; }
  T operator+(T x) { return x + 70; }
  template <class U> U t(U x) { return x + 11; }
  END
  T h(T x) { return f(x) + (*this)(x); }
  struct In { T q() { return 1; }
  VARIANT
    T q() { return N + 1; }
  END
  };
};
template <class T, int N> T C<T, N>::only(T x) { return f(x, 1); }
template <class T> struct C<T *> { int f() { return 1; }
  VARIANT
  int f() { return 2; }
  END
};
}
template <class T> struct D : n::C<T> { int z; int g() { return this->f(5) + z; }
#pragma omp begin declare variant match(construct={parallel})
  int g() { return -1; }
#pragma omp end declare variant
};
template struct n::C<short>;
int main() {
  n::C<int> a{3}; n::C<long, 5> b{4}; const n::C<int> c{7};
  printf("%d %ld %d %d\n", a.f(5), b.f(5), c.f(1), a.h(6));
  printf("%d %d %d %ld\n", a.f(5, 2), a.only(9), a(1), b + 1);
  printf("%d %ld %d %ld\n", a.t(1), b.t(2L), n::C<int, 8>::In().q(), n::C<long>::In().q());
  printf("%d\n", n::C<int *>().f());
  D<int> d; d.v = 2; d.z = 100; int in = 0;
#pragma omp parallel num_threads(2) reduction(+ : in)
  in += d.g();
  printf("%d %d\n", d.g(), in); }
