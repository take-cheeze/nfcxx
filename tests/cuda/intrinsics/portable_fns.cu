// Device functions that are C++ in the device unit, so every target has them: memmove, memcmp, strlen, strcmp, __brev, __mulhi,
// __umul64hi, umin, llmax, __sad, __urhadd, the conversions of doubles, atomicXor, atomicInc, atomicAdd of doubles and the 64-bit
// signed atomicMin and atomicMax (loops of compare-and-swap). Against host results. -DMUTANT: one result is off by one.
#include <cuda_runtime.h>
#include <stdio.h>
#include <string.h>
#ifdef MUTANT
#define MUTATION 1
#else
#define MUTATION 0
#endif
__global__ void k(int *p, double *d, long long *s, int n) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  char a[8] = "abcdefg", b[8];
  memmove(b, a, 8);
  b[3] += (char)(i & 1);
  p[i] = (int)__brev((unsigned)i) + __mulhi(i << 20, i << 15) + MUTATION + (int)__umul64hi((unsigned long long)i << 40, 1ull << 30) + (int)strlen(a) + memcmp(a, b, 8) + strcmp(a, b)
       + (int)umin(i, 7u) + (int)llmax(i, 3) + __double2int_rz(i * 1.5) + (int)__sad(i, 50, 1u) + (int)__urhadd(i, 3u) + __double2hiint((double)i);
  atomicXor(&p[n], 1 << (i % 31));
  atomicInc((unsigned *)&p[n + 1], 6u);
  atomicAdd(&d[0], 0.5 * i);
  atomicMin(&s[0], (long long)(i - 50) << 33);
  atomicMax(&s[1], (long long)(i - 50) << 33);
}
int main() {
  const int n = 200;
  int *p, hp[n + 2] = {};
  double *d, hd = 0;
  long long *s, hs[2] = {0, 0};
  cudaMalloc(&p, sizeof hp), cudaMalloc(&d, 8), cudaMalloc(&s, 16);
  cudaMemcpy(p, hp, sizeof hp, cudaMemcpyHostToDevice), cudaMemcpy(d, &hd, 8, cudaMemcpyHostToDevice), cudaMemcpy(s, hs, 16, cudaMemcpyHostToDevice);
  k<<<(n + 63) / 64, 64>>>(p, d, s, n);
  cudaMemcpy(hp, p, sizeof hp, cudaMemcpyDeviceToHost), cudaMemcpy(&hd, d, 8, cudaMemcpyDeviceToHost), cudaMemcpy(hs, s, 16, cudaMemcpyDeviceToHost);
  int wrong = 0, x = 0;
  unsigned inc = 0;
  double sum = 0;
  for (int i = 0; i < n; i++) {
    unsigned r = 0;
    for (int j = 0; j < 32; j++) r |= (((unsigned)i >> j) & 1u) << (31 - j);
    char a[8] = "abcdefg", b[8];
    memmove(b, a, 8);
    b[3] += (char)(i & 1);
    union { double d; long long l; } u; u.d = (double)i;
    const int e = (int)r + (int)(((long long)(i << 20) * (long long)(i << 15)) >> 32) + (int)(unsigned long long)((((unsigned __int128)i << 40) << 30) >> 64) + 7 + ((i & 1) ? -1 : 0) * 2
                + (i < 7 ? i : 7) + (i > 3 ? i : 3) + (int)(i * 1.5) + 1 + (i > 50 ? i - 50 : 50 - i) + (i + 4) / 2 + (int)(u.l >> 32);
    if (hp[i] != e) { if (!wrong++) printf("wrong at %d: %d, expected %d\n", i, hp[i], e); }
    x ^= 1 << (i % 31), inc = inc >= 6u ? 0 : inc + 1, sum += 0.5 * i;
  }
  if (hp[n] != x || hp[n + 1] != (int)inc || hd != sum || hs[0] != (long long)-50 << 33 || hs[1] != (long long)(n - 51) << 33) wrong++, printf("wrong: atomics %d %d %g %lld %lld\n", hp[n] == x, hp[n + 1], hd, hs[0], hs[1]);
  printf("portable functions: no error, %d mismatches\n", wrong);
  return 0;
}
