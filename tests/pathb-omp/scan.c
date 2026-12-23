#include <stdio.h>
typedef struct { int a; long b; } G;
#pragma omp declare reduction(jn : G : omp_out.a += omp_in.a, omp_out.b += omp_in.b)
int main(void) {
  int a[50], b[50], c[50], i, s = 5, m = 0; long t = 1; double d[50]; double x = 0; G g = { 1, 2 }, h[50];
  for (i = 0; i < 50; i++) a[i] = (i * 7) % 11;
#pragma omp parallel for reduction(inscan, + : s)
  for (i = 0; i < 50; i++) { s += a[i];
#pragma omp scan inclusive(s)
    b[i] = s; }
  for (i = 0; i < 50; i += 7) printf("%d ", b[i]); printf("%d\n", s);
#pragma omp parallel num_threads(3)
#pragma omp for reduction(inscan, + : s, x) reduction(inscan, max : m)
  for (i = 0; i < 50; i++) { c[i] = s; d[i] = x + m;
#pragma omp scan exclusive(s, x, m)
    { s += a[i]; x += 0.5; if (i % 9 > m) m = i % 9; } }
  for (i = 0; i < 50; i += 7) printf("%d %g ", c[i], d[i]); printf("%d %g %d\n", s, x, m);
#pragma omp simd reduction(inscan, + : s)
  for (i = 0; i < 50; i++) { s += a[i];
#pragma omp scan inclusive(s)
    b[i] = s; }
  for (i = 0; i < 50; i += 7) printf("%d ", b[i]); printf("%d\n", s);
#pragma omp parallel for simd reduction(inscan, * : t) reduction(inscan, jn : g)
  for (i = 0; i < 40; i++) { t = t * (a[i] % 3 + 1) % 1000003; g.a++; g.b += i;
#pragma omp scan inclusive(t, g)
    h[i] = g; }
  printf("%d %ld %d %ld %d %ld\n", h[0].a, h[0].b, h[17].a, h[17].b, g.a, g.b);
  return 0;
}
