#include <cstdio>
template <int N> int step() {
  static long v = N;
#pragma omp threadprivate(v)
  return (int)++v;
}
struct K { int go() { static int z; 
#pragma omp threadprivate(z)
 z += 2; return z; } };
int main() {
  int s = 0;
#pragma omp parallel num_threads(3) reduction(+ : s)
  { step<5>(); s += step<5>() + step<100>(); K k; k.go(); s += k.go(); }
  printf("%d %d\n", s, step<100>());
}
