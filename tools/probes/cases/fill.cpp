// A hot int->float fill: out[i] = (float)(i % 97) * 0.5f. The conversion's destination last held the previous iteration's product.
#include <cstdio>
#include <ctime>
static float out[1 << 14];
__attribute__((noinline)) void fill(float* o, int n) { for (int i = 0; i < n; i++) o[i] = (float)(i % 97) * 0.5f; }
int main() {
  timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
  for (int r = 0; r < 20000; r++) fill(out, 1 << 14);
  clock_gettime(CLOCK_MONOTONIC, &t1);
  double s = 0; for (int i = 0; i < (1 << 14); i++) s += out[i];
  std::printf("%.1f\n", s);
  std::fprintf(stderr, "TIME %.3f\n", (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) * 1e-9);
}
