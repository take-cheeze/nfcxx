// launches without waits: each one's result depends on the one before
#include <cuda_runtime.h>
#include <cstdio>
#include <vector>
__global__ void step(unsigned *x, unsigned k) { if (threadIdx.x == 0 && blockIdx.x == 0) x[0] = x[0] * 1664525u + k; }
__global__ void heavy(unsigned *y, int n, unsigned *x) {   // slow, and reads x at its end
  unsigned a = blockIdx.x * 256u + threadIdx.x;
  for (int i = 0; i < n; i++) a = a * 1103515245u + 12345u + (a >> 7);
  y[blockIdx.x * 256 + threadIdx.x] = a ^ x[0];
}
__global__ void fill(unsigned *z, unsigned v) { z[blockIdx.x * 256 + threadIdx.x] = v; }
__global__ void sum(const unsigned *z, unsigned *x) { if (threadIdx.x == 0) atomicAdd(x + 1, z[blockIdx.x * 256]); }
int main() {
  unsigned *x, *y, *z;
  if (cudaMalloc(&x, 16) != cudaSuccess) return 77;
  cudaMalloc(&y, 4096 * 256 * 4); cudaMalloc(&z, 4096 * 256 * 4);
  int wrong = 0;
  for (int round = 0; round < 6; round++) {
    cudaMemset(x, 0, 16);
    unsigned want = 0, want_sum = 0;
    for (unsigned k = 1; k <= 400; k++) {
      step<<<1, 32>>>(x, k); want = want * 1664525u + k;
      if (k % 7 == round) heavy<<<4096, 256>>>(y, 2000, x);
      if (k % 5 == 0) { fill<<<4096, 256>>>(z, k); sum<<<4096, 256>>>(z, x); want_sum += 4096u * k; }
    }
    unsigned got[4];
    cudaMemcpy(got, x, 16, cudaMemcpyDeviceToHost);
    std::printf("round %d: chain %s, fill then sum %s\n", round, got[0] == want ? "ok" : "WRONG", got[1] == want_sum ? "ok" : "WRONG");
    wrong += (got[0] != want) + (got[1] != want_sum);
  }
  std::printf("%s the order of launches: %d wrong\n", wrong ? "FAIL" : "ok  ", wrong);
  return wrong != 0;
}
