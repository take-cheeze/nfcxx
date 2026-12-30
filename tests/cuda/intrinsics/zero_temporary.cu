// A function that returns an aggregate of zeros (`return {0, false};`): the front end makes a static object for the value,
// and the emitter took every zero static for CUDA's __shared__, which nothing zeroes. The first kernel leaves its
// block's shared memory full of ones; the second, with no shared memory of its own, must still read zeros.
#include <cstdio>
#include <cuda_runtime.h>

struct Val {
  long long v;
  bool u;
};
struct Wide {
  long long a, b, c, d;
};
__device__ __noinline__ Val zero() { return {0, false}; }
__device__ __noinline__ Val seven() { return {7, false}; }
__device__ __noinline__ Wide wide_zero() { return {0, 0, 0, 0}; }

__global__ void fill() {
  __shared__ long long junk[4096];
  for (int i = threadIdx.x; i < 4096; i += blockDim.x) junk[i] = -1;
  __syncthreads();
}

__global__ void read(long long *out) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  const Val z = zero(), s = seven();
  const Wide w = wide_zero();
#ifdef MUTANT
  out[i] = z.v * 1000 + (z.u ? 100 : 0) + s.v + w.a + w.b + w.c + w.d + 1;
#else
  out[i] = z.v * 1000 + (z.u ? 100 : 0) + s.v + w.a + w.b + w.c + w.d;
#endif
}

int main() {
  const int n = 256 * 64;
  static long long h[256 * 64];
  long long *d;
  cudaMalloc(&d, sizeof h);
  int wrong = 0;
  cudaError_t err = cudaSuccess;
  for (int round = 0; round < 4; round++) {
    fill<<<64, 256>>>();
    read<<<64, 256>>>(d);
    const cudaError_t e = cudaDeviceSynchronize();
    if (e != cudaSuccess) err = e;
    cudaMemcpy(h, d, sizeof h, cudaMemcpyDeviceToHost);
    for (int i = 0; i < n; i++) wrong += h[i] != 7;
  }
  printf("zero temporary: %s, %d mismatches\n", cudaGetErrorString(err), wrong);
  return wrong != 0;
}
