// The kernels here call functions of lib.cu; `helper` is a static of both units.
#include <cuda_runtime.h>
#include <stdio.h>
#define OWN 1
#include "dev.cuh"
static __device__ int helper(int x) { return x + 1; }
__global__ void ka(int *b, int n) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i < n) b[i] = scale(helper(i), 3) + twice(i) + own(0);   // 3 * (i + 1) + 100 + 2 * i + 1
}
template <int K> __global__ void kt(int *b, int n) {
  int i = threadIdx.x;
  if (i < n) b[i] = chain(i) + K;   // 7 * i + 5 + K
}
void run_lib(int *b, int n);
int main() {
  int b[1];
  ka<<<1, 64>>>(b, 1);
  kt<40><<<1, 64>>>(b, 1);
  both<<<1, 64>>>(b, 1);
  run_lib(b, 1);
  puts("done");
}
