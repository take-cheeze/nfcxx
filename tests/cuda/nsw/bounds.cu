// A bounds check still tests the index the source computes when its address is a 64-bit sum (NFCXX_CUDA_NSW): a[(t + 2) * n]
// of a thread's local array of 16 is in range for n = 0 and out of it for threads 14 and up with n = 1, where the kernel
// must trap.
#include <cuda_runtime.h>
#include <stdio.h>
#include <stdlib.h>

__global__ void k(int *out, int n) {
  int a[16];
  for (int i = 0; i < 16; ++i) a[i] = i * 3 + (int)threadIdx.x;
  const int t = threadIdx.x;
  out[t] = a[(t + 2) * n] + a[(t + 2) * n + 1];
}

int main(int argc, char **argv) {
  const int n = argc > 1 ? atoi(argv[1]) : 0;
  int *d = 0; cudaMalloc((void **)&d, 32 * sizeof(int));
  k<<<1, 32>>>(d, n);
  cudaError_t e = cudaDeviceSynchronize();
  int h[32] = {0}; cudaMemcpy(h, d, sizeof h, cudaMemcpyDeviceToHost);
  int bad = 0;
  for (int t = 0; t < 32 && e == cudaSuccess; t++) bad += h[t] != 2 * t + 3;
  printf("bounds n=%d: %s, %d mismatches\n", n, cudaGetErrorString(e), bad);
  return 0;
}
