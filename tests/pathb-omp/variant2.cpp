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
  std::printf("%d %d %g %ld\n", a, b, c, d);
}
