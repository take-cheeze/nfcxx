// Variants of templates that are only declared, or whose parameters have no names. The functions that are not defined here must not be called.
#include <cstdio>
void f01() { puts("f01"); }
#pragma omp declare variant(f01) match(user={condition(N > 0)})
template <int N> void f02();
template <> void f02<0>();
template <int N> void f03() { printf("f03<%d>\n", N); }
#pragma omp declare variant(f03<N>) match(user={condition((T)N)}, implementation={vendor("gnu")})
template <int N, class T> void f04();
template <int N, class T = int> void f05(T) { printf("f05<%d>\n", N); }
#pragma omp declare variant(f05<N>) match(user={condition(N)})
template <int N> void f06(int) { printf("f06<%d>\n", N); }
template <int N> struct S {
  int s = 7;
  template <class T> void f11(T x) { printf("S<%d>::f11 %d %d\n", N, (int)x, s); }
#pragma omp declare variant(f11<T>) match(user={condition(score(N) : N)})
  template <class T> void f12(T) { printf("S<%d>::f12\n", N); }
#pragma omp declare variant(f11<T>) match(user={condition(N)})
  template <class T> void f14(T);
  static void f15(long x) { printf("S<%d>::f15 %ld\n", N, x); }
#pragma omp declare variant(f15) match(construct={parallel})
  static void f16(long);
};
template <> void f02<0>() { puts("f02<0>"); }
#pragma omp declare variant(f01) match(user={condition(1)})
template <int N> void f20() { puts("f20"); }
template <> void f20<0>() { puts("f20<0>, which has no variant"); }
#pragma omp declare variant(f03<8>) match(user={condition(1)})
template <> void f20<2>() { puts("f20<2>"); }
template <int N> struct M {
#pragma omp declare variant(f01) match(user={condition(1)})
  static void m() { puts("m"); }
};
template <> void M<1>::m() { puts("M<1>::m"); }
int main() {
  f20<0>();
  f20<1>();
  f20<2>();
  M<1>::m();
  M<2>::m();
  f02<1>();
  f02<0>();
  f04<1, long>();
  f04<2, short>();
  f06<1>(5);
  f06<0>(5);
  S<1> s;
  s.f12(1);
  s.f12(2.5);
  s.f14(3LL);
  S<0> t;
  t.f12(4);
#pragma omp parallel num_threads(1)
  S<3>::f16(9);
}
