// declare variant in C++: the variant with the parameters of the function, among overloads.
#include <cstdio>
int twice(int x) { return 2 * x + 1000; }
double twice(double x) { return 2 * x + 0.5; }
long host(long x) { return x + 1; }
#pragma omp declare variant(twice) match(construct = {parallel})
int one(int x) { return x; }
#pragma omp declare variant(twice) match(construct = {parallel})
double one(double x) { return x; }
#pragma omp declare variant(host) match(device = {arch(x86_64, aarch64)})
#pragma omp declare variant(host) match(device = {kind(cpu, host)})
long plain(long x) { return x; }
namespace N {
int in(int x) { return x + 300; }
#pragma omp declare variant(in) match(construct = {parallel})
int out(int x) { return x; }
namespace M {
int in(int x) { return x + 700; }
#pragma omp declare variant(N::M::in) match(construct = {for})
int out(int x) { return x; }
}
}
struct K {
  static int fast(int x) { return x + 50; }
#pragma omp declare variant(fast) match(construct = {parallel})
  static int slow(int x) { return x; }
  int add;
  int mfast(int x) { return x + add + 5; }
#pragma omp declare variant(mfast) match(construct = {parallel})
  int mslow(int x) { return x + add; }
};
template <class T> T use(T x) { return one(x); }
int main() {
  int a = one(1), b = 0;
  double c = 0;
  long d = plain(4);
#pragma omp parallel num_threads(1) reduction(+ : b, c)
  {
    b += one(1) + use(3);
    c += one(1.0);
    auto f = [](int x) { return one(x); };
    b += f(10);
  }
  int e = N::out(1) + N::M::out(1) + K::slow(1);
  K k{20};
  e += k.mslow(1);
#pragma omp parallel for num_threads(2) reduction(+ : e)
  for (int i = 0; i < 2; i++) e += N::out(1) + N::M::out(1) + K::slow(1) + k.mslow(1);
  std::printf("%d\n", e);
  std::printf("%d %d %g %ld\n", a, b, c, d);
}
