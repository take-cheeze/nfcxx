// declare variant on templates: each instance has its own variant.
#include <cstdio>
#include <memory>
#include <string>
template <class T> T v(T x) { return x + 100; }
template <class T, int N> T w(T x) { return x + N; }
#pragma omp declare variant(v<int>) match(construct = {parallel})
int f(int x) { return x; }
#pragma omp declare variant(v<T>) match(construct = {parallel})
template <class T> T g(T x) { return x; }
#pragma omp declare variant(v) match(construct = {parallel})
template <class T> T h(T x) { return x; }
#pragma omp declare variant(w<T, 7>) match(construct = {parallel})
#pragma omp declare variant(w<T, 9>) match(construct = {parallel, for})
template <class T> T k(T x) { return x; }
template <class T> struct S {
  T a;
  T m2(T x) { return x + a + 1000; }
#pragma omp declare variant(m2) match(construct = {parallel})
  T m(T x) { return x + a; }
};
#pragma omp declare variant(v<T>) match(construct = {parallel})
template <class T> T unused(T x) { return x; }
#pragma omp declare variant(v<T>) match(construct = {parallel})
template <class T> T later(T);
template <class T> T later(T x) { return x; }
template <class T> struct Unused {
  T m2(T x) { return x; }
#pragma omp declare variant(m2) match(construct = {parallel})
  T m(T x) { return -x; }
};
template <class T> long own2(std::unique_ptr<T> p, T q) { return *p + q + 5000; }
#pragma omp declare variant(own2) match(construct = {parallel})
template <class T> long own(std::unique_ptr<T> p, T q) { return *p + q; }
int main() {
  S<int> s{2};
  S<long> t{3};
  int a = f(1) + g(1) + h(1) + k(1) + s.m(1), b = 0;
#pragma omp parallel num_threads(1) reduction(+ : b)
  {
    std::printf("%d %d %d %d %d %ld\n", f(1), g(2), h(3), k(4), s.m(5), t.m(6));
    b += (int)g(3L) + (int)h(0.5) + later(1000);
    std::printf("%ld\n", own(std::make_unique<int>(4), 3));
  }
#pragma omp parallel for num_threads(2) reduction(+ : b)
  for (int i = 0; i < 4; i++) b += k(i);
  std::printf("%d %d %ld\n", a, b, own(std::make_unique<int>(4), 3));
}
