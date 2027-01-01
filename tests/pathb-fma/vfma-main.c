#include <math.h>
extern int fma_loop(double*, double*, double*, double*);
int main(void) {
  double a[64], b[64], c[64], out[64];
  for (int i = 0; i < 64; i++) { a[i] = 1.1 * i + 0.7; b[i] = 2.2 - 0.05 * i; c[i] = 3.3 * i; }
  fma_loop(a, b, c, out);
  for (int i = 0; i < 64; i++)
    if (out[i] != fma(a[i], b[i], c[i])) return 1;
  return 0;
}
