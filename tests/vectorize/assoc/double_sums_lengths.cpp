// Sums of doubles, and two sums in one loop for every length from 0 to 45: two vectors a step
// with a sum each, one more vector when an odd one is left, and the scalar tail. The values are small multiples of
// 0.25, so every partial sum is exact and each length must give the sums computed in order here.
#include <cstdio>
__attribute__((noinline)) static double sum(const double *x, int n) {
  double s = 0;
  for (int i = 0; i < n; i++) s += x[i];
  return s;
}
__attribute__((noinline)) static float both(const float *x, const float *y, int n, float *down) {
  float s = 1, d = 3;
  for (int i = 0; i < n; i++) {
    s += x[i] * y[i];
    d += y[i];
  }
  *down = d;
  return s;
}
static double c[50];
static float a[50], b[50];
int main() {
  for (int i = 0; i < 50; i++) {
    c[i] = (double)(i % 11) * 0.25;
    a[i] = (float)(i % 13) * 0.25f;
    b[i] = (float)(i % 7) * 0.5f;
  }
  int bad = 0;
  for (int n = 0; n <= 45; n++) {
    double want = 0;
    float ws = 1, wd = 3, gd = 0;
    for (int i = 0; i < n; i++) {
      want += (double)(i % 11) * 0.25;
      ws += (float)(i % 13) * 0.25f * ((float)(i % 7) * 0.5f);
      wd += (float)(i % 7) * 0.5f;
    }
    double got = sum(c, n);
    float gs = both(a, b, n, &gd);
    if (got != want || gs != ws || gd != wd) {
      std::printf("n=%d: got %.4f %.4f %.4f want %.4f %.4f %.4f\n", n, got, gs, gd, want, ws, wd);
      bad = 1;
    }
  }
  std::printf("lengths ok: %s\n", bad ? "no" : "yes");
  return bad;
}
