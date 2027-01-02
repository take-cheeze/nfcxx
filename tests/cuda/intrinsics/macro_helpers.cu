// Helpers behind a qualifier macro, as FlashSfM's DEV: they stay in the device unit, and the host, which sees no
// __device__ on them either, has stubs for what they call (__shfl_xor_sync of the other integer types, atomicAdd of
// double and of the 64-bit integers).
#include <cuda_runtime.h>
#include <stdio.h>

#define TEST_DEV __device__ __forceinline__

template <typename T> TEST_DEV T warp_sum(T v) {
  for (int off = 16; off > 0; off >>= 1) v += __shfl_xor_sync(0xffffffffu, v, off);
  return v;
}

TEST_DEV void add(double *d, unsigned long long *u, unsigned long *l, int lane) {
  atomicAdd(d, 0.5);
  atomicAdd(u, (unsigned long long)lane << 32);
  atomicAdd(l, (unsigned long)lane);
}

__global__ void kernel(double *d, unsigned long long *u, unsigned long *l, long long *sums) {
  const int lane = threadIdx.x;
  add(d, u, l, lane);
  sums[lane] = (long long)warp_sum((unsigned)lane) + warp_sum((long long)lane << 32) + warp_sum((unsigned long long)lane) +
               warp_sum((long)lane) + warp_sum((unsigned long)lane);
}

int main() {
  double hd = 0, *d;
  unsigned long long hu = 0, *u;
  unsigned long hl = 0, *l;
  long long hs[32], *sums;
  cudaMalloc(&d, sizeof hd); cudaMalloc(&u, sizeof hu); cudaMalloc(&l, sizeof hl); cudaMalloc(&sums, sizeof hs);
  cudaMemset(d, 0, sizeof hd); cudaMemset(u, 0, sizeof hu); cudaMemset(l, 0, sizeof hl);
  kernel<<<1, 32>>>(d, u, l, sums);
  cudaMemcpy(&hd, d, sizeof hd, cudaMemcpyDeviceToHost);
  cudaMemcpy(&hu, u, sizeof hu, cudaMemcpyDeviceToHost);
  cudaMemcpy(&hl, l, sizeof hl, cudaMemcpyDeviceToHost);
  cudaMemcpy(hs, sums, sizeof hs, cudaMemcpyDeviceToHost);
  int bad = (hd != 16.0) + (hu != 496ull << 32) + (hl != 496);
  for (int i = 0; i < 32; i++) bad += hs[i] != 4 * 496 + (496ll << 32);
  printf("macro helpers: %s, %d mismatches\n", cudaGetErrorString(cudaGetLastError()), bad);
  return bad != 0;
}
