/* The loops of tests/vectorize/options.sh, C and C++. */
#include <math.h>
#include <stdio.h>
#ifdef __cplusplus
#define restrict __restrict
#endif
__attribute__((noinline)) void blur(unsigned char *restrict d, const unsigned char *a, int n) {
  for (int i = 0; i < n; i++) {
    int v = (a[i] + 2 * a[i + 1] + a[i + 2]) * 3 / 2 - 40;
    d[i] = (unsigned char)(v < 0 ? 0 : v > 1020 ? 255 : v >> 2);
  }
}
__attribute__((noinline)) void root(float *restrict d, const float *a, int n) {
  for (int i = 0; i < n; i++) d[i] = sqrtf(a[i]);
}
int main(void) {
  static unsigned char a[1002], d[1000];
  static float f[1000], g[1000];
  volatile int bad = 0;
  for (int i = 0; i < 1002; i++) a[i] = (unsigned char)(i * 37 ^ i >> 3);
  for (int i = 0; i < 1000; i++) f[i] = (float)i * (float)i;
  blur(d, a, 1000);
  root(g, f, 1000);
  for (int i = 0; i < 1000; i++) {
    int v = (a[i] + 2 * a[i + 1] + a[i + 2]) * 3 / 2 - 40;
    v = v < 0 ? 0 : v > 1020 ? 255 : v >> 2;
    if (d[i] != v || g[i] != (float)i) {
      printf("%d: %d for %d, %g\n", i, d[i], v, (double)g[i]);
      bad = 1;
    }
  }
  return bad;
}
