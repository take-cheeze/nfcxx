#include <cuda_runtime.h>
#define OWN 2
#include "dev.cuh"
__device__ int deep(int x);
static __device__ int helper(int x) { return x + 100; }
__device__ int scale(int x, int k) { return x * k + helper(0); }
__device__ int chain(int x) { return deep(x) + 5; }   // no kernel here calls it
__global__ void kb(int *b, int n) {
  int i = threadIdx.x;
  if (i < n) b[i] = scale(i, 2) + own(0);   // 2 * i + 102
}
void run_lib(int *b, int n) {
  kb<<<1, 64>>>(b, n);
  both<<<1, 64>>>(b, n);
}
