// A kernel's `const T *__restrict__` parameters are read through the read-only data cache (ld.global.nc), as nvcc
// reads them: the IR marks them (noalias-ro), and the PTX emitter follows the pointers made from them through offsets,
// element addresses, casts and the parameters of an inlined helper. run.sh checks the PTX:
//   - a, b, the helper's load of b and the template kernel's int4 load of x are ld.global.nc (4);
//   - the non-const restrict pointer y (written) and the plain const pointer `plain` are ld.global;
//   - `pick ? a : y` may reach memory the kernel writes, so the load through it is ld.global, not .nc.
#include <cstdio>
#include <cuda_runtime.h>

__device__ __forceinline__ float at3(const float *p, int i) { return p[i + 3]; }

__global__ void axpy(const float *__restrict__ a, const float *__restrict__ b, float *__restrict__ y, int n, int pick) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  const float *m = pick ? a : y;   // a merge of read-only and written memory: plain ld.global
  float v = a[i] * b[i] + at3(b, i) + m[i];
  y[i] = v;
}

template <int K> __global__ void sum4(const int4 *__restrict__ x, const float *plain, float *out, int n) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i < n) {
    int4 v = x[i];
    out[i] = (float)(v.x + v.y + v.z + v.w) * K + plain[i];
  }
}

int main() {
  const int n = 1000;
  float *a, *b, *y, *o;
  int4 *x;
  cudaMallocManaged(&a, n * sizeof(float));
  cudaMallocManaged(&b, (n + 3) * sizeof(float));
  cudaMallocManaged(&y, n * sizeof(float));
  cudaMallocManaged(&o, n * sizeof(float));
  cudaMallocManaged(&x, n * sizeof(int4));
  for (int i = 0; i < n; i++) { a[i] = i; y[i] = 1; x[i] = make_int4(i, 1, 2, 3); }
  for (int i = 0; i < n + 3; i++) b[i] = i % 7;
  axpy<<<(n + 127) / 128, 128>>>(a, b, y, n, 0);   // m = y
  sum4<2><<<(n + 127) / 128, 128>>>(x, y, o, n);
  cudaError_t e = cudaDeviceSynchronize();
  int bad = 0;
  for (int i = 0; i < n; i++) {
    float want = (float)i * (i % 7) + (i + 3) % 7 + 1.0f;
    if (y[i] != want) bad++;
    if (o[i] != (i + 6) * 2.0f + want) bad++;
  }
  printf("restrict nc: %s, %d mismatches\n", e == cudaSuccess ? "no error" : cudaGetErrorString(e), bad);
  return bad != 0;
}
