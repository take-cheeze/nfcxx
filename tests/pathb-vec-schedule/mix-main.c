#include <math.h>
#include <stdio.h>
int mix(double *, double *, double *, double *, double *, int);
int main(void) {
  double a[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  double b[8] = {1, 2, 1, 2, 1, 2, 1, 2};
  double d[8] = {1, 1, 2, 2, 3, 3, 4, 4};
  double e[8] = {2, 3, 4, 5, 6, 7, 8, 9};
  double c[8];
  mix(a, b, d, e, c, 8);
  int bad = 0;
  for (int i = 0; i < 8; i++) {
    // t1 = r + r, t2 = t1 + t1, s = q + t2, with r = d*e and q = a/b.
    double want = a[i] / b[i] + 4.0 * (d[i] * e[i]);
    if (fabs(c[i] - want) > 1e-9) { printf("c[%d] = %g, want %g\n", i, c[i], want); bad = 1; }
  }
  printf("mix ok\n");
  return bad;
}
