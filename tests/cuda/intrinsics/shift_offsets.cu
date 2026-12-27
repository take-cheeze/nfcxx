// Elements at (j + q) >> 1 of an unrolled loop (mem_opt.cpp, shifts): one base and constant distances when j is a multiple of the step, and
// the plain sums when it is not, when q is past the step, when j is negative, when the
// sum wraps, when two paths give different sums, and when j moves on after a copy of it.
#include <cuda_runtime.h>
#include <stdio.h>

constexpr int N = 32, OUT = 8;

__global__ void k(int *o, const int *in, int n, int odd, int below) {
  __shared__ int s[128];
  for (int i = threadIdx.x; i < 128; i += blockDim.x) s[i] = in[i];
  __syncthreads();
  const int t = threadIdx.x;
  int r[OUT] = {};
  for (int j = 0; j < n; j += 16) {
#pragma unroll
    for (int q = 0; q < 16; q += 2) r[0] = r[0] * 3 + s[((j + q) >> 1) + t];
  }
  for (int j = odd; j < n; j += 16) {
#pragma unroll
    for (int q = 0; q < 16; q += 3) r[1] = r[1] * 3 + s[((j + q) >> 1) + t];
  }
  for (int j = 0; j < n; j += 4) {
#pragma unroll
    for (int q = 0; q < 12; q += 1) r[2] = r[2] * 3 + s[((j + q) >> 2) + t];
  }
  for (int j = below; j < 0; j += 8) {
#pragma unroll
    for (int q = 0; q < 8; q += 2) r[3] = r[3] * 3 + s[64 + ((j + q) >> 1) + t];
  }
  int j = 0;
  for (int a = 0; a < n; a += 16) {
    const int before = j;
    for (int b = 0; b <= t % 3; b++) j += 8;
    r[4] = r[4] * 3 + s[((before + 2) >> 1) + t] + 5 * s[(((j + 2) >> 1) & 63) + t] + 7 * s[(((j + 6) >> 1) & 63) + t];
  }
  for (unsigned u = 0; u < (unsigned)n; u += 8) {
#pragma unroll
    for (unsigned q = 0; q < 8; q++) r[5] = r[5] * 3 + s[((u + q) >> 2) + t];
  }
  unsigned down = 0;  // the sum wraps: 0xfffffff8 + 12 is 4
  for (int a = 0; a < n; a += 16) {
    r[6] = r[6] * 3 + (int)((down + 12) >> 2);
    down -= 8;
  }
  for (int j = odd & ~15; j < n; j += 16) {  // two sums on two paths
    int m = j + 2;
    for (int b = 0; b < t % 3; b++) m = j + 6;
    r[7] = r[7] * 3 + s[(m >> 1) + t];
  }
  for (int i = 0; i < OUT; i++) o[OUT * t + i] = r[i];
}

int main() {
  int *o, *in;
  cudaMallocManaged(&o, OUT * N * sizeof(int));
  cudaMallocManaged(&in, 128 * sizeof(int));
  for (int i = 0; i < 128; i++) in[i] = i * i * 7 + 3 * i + 1;
  const int n = 64;
  int bad = 0;
  for (int odd = 0; odd < 4; odd++) {
    const int below = -32 - 4 * odd;
    k<<<1, N>>>(o, in, n, odd, below);
    if (cudaDeviceSynchronize() != cudaSuccess) { printf("shift offsets: error\n"); return 1; }
    for (int t = 0; t < N; t++) {
      unsigned r[OUT] = {};
      for (int j = 0; j < n; j += 16) for (int q = 0; q < 16; q += 2) r[0] = r[0] * 3 + in[(j + q) / 2 + t];
      for (int j = odd; j < n; j += 16) for (int q = 0; q < 16; q += 3) r[1] = r[1] * 3 + in[(j + q) / 2 + t];
      for (int j = 0; j < n; j += 4) for (int q = 0; q < 12; q++) r[2] = r[2] * 3 + in[(j + q) / 4 + t];
      for (int j = below; j < 0; j += 8) for (int q = 0; q < 8; q += 2) r[3] = r[3] * 3 + in[(128 + j + q) / 2 + t];
      int j = 0;
      for (int a = 0; a < n; a += 16) {
        const int before = j;
        j += 8 * (t % 3 + 1);
        r[4] = r[4] * 3 + in[(before + 2) / 2 + t] + 5 * in[(j + 2) / 2 % 64 + t] + 7 * in[(j + 6) / 2 % 64 + t];
      }
      for (int u = 0; u < n; u += 8) for (int q = 0; q < 8; q++) r[5] = r[5] * 3 + in[(u + q) / 4 + t];
      for (unsigned a = 0; a < 4; a++) r[6] = r[6] * 3 + (0u - 8 * a + 12) / 4;
      for (int j = 0; j < n; j += 16) r[7] = r[7] * 3 + in[(j + (t % 3 ? 6 : 2)) / 2 + t];
      for (int i = 0; i < OUT; i++) bad += o[OUT * t + i] != (int)r[i];
    }
  }
  printf("shift offsets: no error, %d wrong\n", bad);
  return bad != 0;
}
