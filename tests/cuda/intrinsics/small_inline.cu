// With the emitter's inlining depth cut (NFCXX_INLINE_DEPTH=0, for kernels too big for ptxas), small functions still
// inline: a __forceinline__ helper and a one-line wrapper leave no call in the kernel, a large function stays one.
// run.sh checks the values, and the calls in the PTX with and without NFCXX_INLINE_SMALL=0.
#include <cstdio>
#include <cuda_runtime.h>

struct Cursor {
  const int *v;
  int n;
  __host__ __device__ __forceinline__ int at(int i) const { return i < n ? v[i] : 0; }
};
__host__ __device__ inline int twice(int x) { return x * 2; }
__host__ __device__ __noinline__ int mix(const Cursor &c, int i) {   // large: stays a call
  int h = 17;
  for (int k = 0; k < 6; k++) {
    h = h * 31 + c.at(i + k);
    h ^= h >> 7;
    h += twice(c.at(i + 2 * k)) + (h << 3);
    if (h & 1) h = h * 5 + 1; else h = h / 3 - 7;
    h ^= c.at(k) * (k + 1);
    h = (h << 5) - h + c.at(i ^ k);
  }
  return h;
}
__global__ void k(const int *in, int *out, int n) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  Cursor c{in, n};
#ifdef MUTANT
  out[i] = twice(c.at(i)) + c.at(i + 1) + mix(c, i) + 1;
#else
  out[i] = twice(c.at(i)) + c.at(i + 1) + mix(c, i);
#endif
}
int main() {
  const int n = 4096;
  static int h[4096], o[4096];
  for (int i = 0; i < n; i++) h[i] = (i * 2654435761u) >> 20;
  int *din, *dout;
  cudaMalloc(&din, sizeof h); cudaMalloc(&dout, sizeof o);
  cudaMemcpy(din, h, sizeof h, cudaMemcpyHostToDevice);
  k<<<n / 256, 256>>>(din, dout, n);
  const cudaError_t e = cudaDeviceSynchronize();
  cudaMemcpy(o, dout, sizeof o, cudaMemcpyDeviceToHost);
  Cursor c{h, n};
  int wrong = 0;
  for (int i = 0; i < n; i++) wrong += o[i] != twice(c.at(i)) + c.at(i + 1) + mix(c, i);
  printf("small inline: %s, %d mismatches\n", cudaGetErrorString(e), wrong);
  return wrong != 0;
}
