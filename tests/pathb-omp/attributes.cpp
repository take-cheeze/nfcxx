// `[[omp::directive(...)]]` and `[[omp::sequence(...)]]` are directives; other attributes may stand with them or between a #pragma and its statement.
#include <cstdio>
int g, tp;
#define D(...) [[omp::directive(__VA_ARGS__)]]
[[omp::directive(threadprivate(g))]];
#if __has_attribute(omp::directive) != 1 || __has_cpp_attribute(omp::sequence) != 1 || !__has_attribute(__omp__::__directive__) || __has_attribute(omp::foo)
#error the attributes are not known
#endif
#if !__has_attribute(__noinline__) || !__has_attribute(gnu::noinline) || !__has_attribute(gnu::__noinline__) || __has_attribute(gnu::foo)
#error the other attributes changed
#endif

template <int N, class T> T sum(T n) {
  T s = 0;
  [[omp::directive(parallel for, reduction(+:s), num_threads(N))]] for (T i = 0; i < n; i++) s += i;
  return s;
}

int v() { return 2; }
[[omp::directive(declare variant(v), match(construct={parallel}))]] int base();
int base() { return 1; }

struct S {
  int m = 0;
  void f() { [[omp::directive(parallel num_threads(4))]] { [[omp::directive(atomic)]] m++; } }
  int simd [[gnu::noinline, omp::directive(declare simd uniform(this))]] (int y) { return y; }
};
[[omp::directive(threadprivate(tp))]];

int main() {
  int a[3] = {1, 2, 3}, n = 0, x = 0, r = 0;
  auto l = [](int q) { return q; };
  D(parallel num_threads(2)) { D(critical) n++; }
  [[using omp: sequence(directive(parallel num_threads(3)), directive(single))]] x++;
  [[omp::sequence(omp::directive(parallel num_threads(2)), directive(master))]] { x += 10; }
  if (n) [[omp::directive(parallel num_threads(2) if(n > 100))]] x += 100; else x = 0;
  for (int i = 0; i < 2; i++) [[omp::directive(simd)]] for (int j = 0; j < 2; j++) x++;
  [[omp::directive(parallel num_threads(1))]] r = base();
  auto k = [&] { [[omp::directive(parallel num_threads(2) reduction(+:r))]] r += 5; };
  k();
  [[likely, omp::sequence(directive(parallel num_threads(1)), directive(task))]] { x += 1000; }
#pragma omp parallel num_threads(4)
  [[likely]] {
#pragma omp atomic
    n++;
  }
  if (n)
#pragma omp parallel num_threads(4)
    [[likely]] {
      D(atomic) n++;
    }
  S s;
  s.f();
  switch (n) { case 10: { [[omp::directive(barrier)]]; } x += 7; [[fallthrough]]; default: ; }
  [[omp::directive(parallel num_threads(2), copyin(tp, g))]] { tp = g = 1; }
  [[omp::directive(error at(execution), severity(warning), message("a (b,\t\"q\") \\ c"))]];
  printf("%d %d %d %d %d %d %d %ld %d\n", l(a[1]), n, x, r, base(), s.m, sum<3>(10), sum<2>(100L), s.simd(3));
}
