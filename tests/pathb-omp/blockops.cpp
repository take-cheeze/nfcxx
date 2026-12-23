#include <cstdio>
struct G { int a; };
#pragma omp declare reduction(+ : G : omp_out.a += omp_in.a) initializer(omp_priv = G{0})
template <class T> T tf(T x) { struct L { T v; } l = { x };
#pragma omp declare reduction(+ : L : omp_out.v += omp_in.v) initializer(omp_priv = L{0})
#pragma omp parallel for reduction(+ : l)
  for (int i = 0; i < 10; i++) l.v += i;
  return l.v; }
int main() {
  struct L { int a; } l = { 0 }; G g = { 0 }; int m = 1;
#pragma omp declare reduction(+ : L : omp_out.a += omp_in.a)
#pragma omp declare reduction(mul : int : omp_out *= omp_in) initializer(omp_priv = 1)
#pragma omp declare reduction(mul : L : omp_out.a = omp_out.a * 2 + omp_in.a * 0) initializer(omp_priv(omp_orig))
#pragma omp parallel for reduction(+ : l) reduction(mul : m)
  for (int i = 0; i < 5; i++) { l.a += i; m *= i + 1; }
  printf("%d %d\n", l.a, m);
  {
#pragma omp declare reduction(mul : int : omp_out += omp_in) initializer(omp_priv = 0)
    int z = 3;
#pragma omp parallel for reduction(mul : z)
    for (int i = 0; i < 5; i++) z += i;
#pragma omp parallel for reduction(mul : l) num_threads(3)
    for (int i = 0; i < 5; i++) ;
    printf("%d %d\n", z, l.a);
  }
#pragma omp parallel for reduction(mul : m)
  for (int i = 0; i < 2; i++) m *= 3;
#pragma omp parallel for reduction(+ : g)
  for (int i = 0; i < 5; i++) g.a += i;
  printf("%d %d %d %g\n", m, g.a, tf(3), tf(1.5));
  return 0;
}
