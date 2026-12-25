// `declare variant` as an attribute after the name in a declarator, or after `template <...>`: it belongs to that declaration alone.
#include <cstdio>
int f7(int l) { return l + 6; }
int f8(int l) { return l + 7; }
[[omp::directive(declare variant(f7), match(construct={parallel}))]]
int f9 [[omp::directive(declare simd uniform(l)), omp::directive(declare variant(f8) match(construct={parallel,for}))]] (int l) { return l + 8; }
int one(int), two [[omp::directive(declare variant(f7) match(construct={parallel}))]] (int), three(int);
int one(int x) { return x + 100; }
int two(int x) { return x + 200; }
int three(int x) { return x + 300; }
struct R {
  int k;
  int v(int x) { return k + x; }
  int b [[omp::directive(declare variant(v) match(construct={parallel}))]] (int x) { return k - x; }
};
template <class T> T tv(T x) { return x * 2; }
template <class T> [[gnu::noinline, omp::directive(declare variant(tv<T>) match(construct={parallel}))]] T ta(T x) { return x * 3; }
template <class T> T tb [[gnu::noinline, omp::directive(declare variant(tv<T>) match(construct={parallel}))]] (T x) { return x * 5; }
template <class T> T unused [[omp::directive(declare variant(tv<T>) match(construct={parallel}))]] (T x) { return x; }
template <class T> struct S {
  T k;
  template <class U> U v(U x) { return k + x; }
  template <class U> U b [[omp::directive(declare variant(v<U>) match(construct={parallel}))]] (U x) { return k - x; }
  T w(T x) { return k * x; }
  T c [[using omp : directive(declare variant(w) match(construct={parallel})), directive(declare simd)]] (T x) { return k + 9 * x; }
};
void all() {
  R r{50};
  S<int> s{50};
  printf("%d %d %d %d %d\n", f9(1), one(1), two(1), three(1), r.b(1));
  printf("%d %d %d %d\n", ta(1), tb(1), s.b(1), s.c(2));
}
#define ALL                                                              \
  printf("%d %d %d %d %d\n", f9(1), one(1), two(1), three(1), r.b(1));   \
  printf("%d %d %d %d\n", ta(1), tb(1), s.b(1), s.c(2));
int main() {
  R r{50};
  S<int> s{50};
  all();
  [[omp::directive(parallel num_threads(1))]] { ALL }
  [[omp::directive(parallel for num_threads(1))]] for (int i = 0; i < 1; i++) { ALL }
}
