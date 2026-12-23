// begin declare variant: the functions defined up to its end are variants; what cannot match here is left out.
#include <cstdio>
#include <cstddef>
int f(int x) { return x; }
double f(double x) { return x; }
namespace N { static int s(int x) { return x; } }
std::size_t len(const char *p);
#pragma omp begin declare variant match(device = {kind(host)})
static int helper;
int f(int x) { return x + 1; }
inline double f(double x) { return x + 0.5; }
namespace N { static int s(int x) { helper += x; return helper + 10; } }
std::size_t len(const char *p) { std::size_t n = 1000; while (*p++) n++; return n; }
#pragma omp end declare variant
#pragma omp begin declare variant match(device = {arch(nvptx64)})
int f(int x) { return __nvvm_no_such_thing(x); }
#pragma omp end declare variant
#pragma omp begin declare variant match(construct = {parallel})
int only(int x) { return x * 2; }
#pragma omp end declare variant
int only(int x) { return x; }
std::size_t len(const char *p) { std::size_t n = 0; while (*p++) n++; return n; }
int main() {
  int a = only(4), b = 0;
#pragma omp parallel num_threads(1) reduction(+ : b)
  b += only(4);
  std::printf("%d %g %d %d %d %d\n", f(1), f(1.0), N::s(1), N::s(1), a, b);
  std::printf("%d\n", (int)len("abc"));
}
