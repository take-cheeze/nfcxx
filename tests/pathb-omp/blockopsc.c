#include <stdio.h>
typedef struct { int a; } G;
#pragma omp declare reduction(jn : G : omp_out.a += omp_in.a)
void put(int *p, int v) { *p = v; }
int main(void) {
  struct L { int a, b; } l = { 0, 0 }, arr[3] = { { 0, 0 } }; G g = { 0 }; int i, m = 1;
#pragma omp declare reduction(jn : struct L : omp_out.a += omp_in.a, omp_out.b += omp_in.b)
#pragma omp declare reduction(mul : int, long : omp_out *= omp_in) initializer(omp_priv = 1)
#pragma omp parallel for reduction(jn : l, arr) reduction(mul : m)
  for (i = 0; i < 5; i++) { l.a += i; l.b += 2 * i; arr[i % 3].b += i; m *= i + 1; }
  printf("%d %d %d %d %d %d\n", l.a, l.b, m, arr[0].b, arr[1].b, arr[2].b);
  {
#pragma omp declare reduction(mul : int : omp_out += omp_in) initializer(put(&omp_priv, 0))
    int z = 3;
#pragma omp parallel for reduction(mul : z)
    for (i = 0; i < 5; i++) z += i;
    printf("%d\n", z);
  }
#pragma omp parallel for reduction(mul : m)
  for (i = 0; i < 2; i++) m *= 3;
#pragma omp parallel for reduction(jn : g)
  for (i = 0; i < 5; i++) g.a += i;
  printf("%d %d\n", m, g.a);
  return 0;
}
