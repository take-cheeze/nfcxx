// the variable of a simd loop: after the loop it has its last value, and no thread reads that as its first one.
#include <cstdio>
int main() {
  int bad = 0;
  static int a[1024];
  for (int r = 0; r < 300; r++) {
    int i = -1, j = -1, k = -1, m = -1, n = -1, s = 0;
#pragma omp parallel for simd num_threads(4)
    for (i = 0; i < 64; i++) a[i] = i;
#pragma omp parallel num_threads(4)
    {
#pragma omp for lastprivate(j) nowait
      for (j = 0; j < 8; j++) a[j] = j;
#pragma omp for simd collapse(2)
      for (k = 0; k < 8; k++)
        for (m = 0; m < 3; m++) a[8 * m + k] = k;
#pragma omp single
#pragma omp taskloop simd
      for (n = 0; n < 9; n += 2) a[n] = n;
    }
    bad += (i != 64) + (j != 8) + (k != 8) + (m != 3) + (n != 10);
#pragma omp teams distribute parallel for simd reduction(+ : s)
    for (int x = 0; x < 1024; ++x) s += a[x] = 1;
    bad += s != 1024;
  }
  std::printf("bad %d %d\n", bad, a[5]);
}
