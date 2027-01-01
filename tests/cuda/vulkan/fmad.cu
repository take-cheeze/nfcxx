// NFCXX_CUDA_FMAD=0 (nvcc's -fmad=false) on the Vulkan target: a product and a sum are rounded each, as on the host
// (tests/cuda/vulkan/run.sh). The numbers are chosen so that one rounding gives another result.
#include <cuda_fp16.h>
#include <cuda_runtime.h>
#include <cstdio>
#include <cstdlib>
#include <vector>

constexpr int N = 1024;
#ifdef NFCXX_NO_DOUBLE   // a device without double (tests/cuda/metal): the two arrays of doubles are of floats
#define DOUBLE float
#else
#define DOUBLE double
#endif

__global__ void sums(const float *a, const DOUBLE *d, float *f, DOUBLE *g, float *h) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  f[i] = a[i] * a[i] - a[N + i];
  g[i] = d[i] * d[i] - d[N + i];
  const __half x = __float2half(a[2 * N + i]);
  h[i] = __half2float(__hsub(__hmul(x, x), __float2half(a[3 * N + i])));
}

// Destroyed after the device is gone (the runtime ends it when the program ends, before what was there at the first kernel): a call
// is refused then. Status 3 when it is not
struct Late {
  void *p = nullptr;
  ~Late() {
    void *q = nullptr;
    if (p && (cudaFree(p) == cudaSuccess || cudaMalloc(&q, 16) == cudaSuccess)) { std::puts("FAIL a call after the end"); std::fflush(stdout); std::_Exit(3); }
  }
} late;

int main() {
  int n = 0;
  if (cudaGetDeviceCount(&n) != cudaSuccess || n == 0) return 77;
  std::vector<float> a(4 * N), f(N), h(N);
  std::vector<DOUBLE> d(2 * N), g(N);
  for (int i = 0; i < N; i++) {   // x * x rounded: the difference is 0 with two roundings, and what the rounding cut with one
    a[i] = 1.0f + (float)(2 * i + 1) / 8388608.0f * 1025.0f;
    a[N + i] = a[i] * a[i];
    d[i] = static_cast<DOUBLE>(1.0 + (2 * i + 1) * 1048577.0 / 4503599627370496.0 * 65537.0);
    d[N + i] = d[i] * d[i];
    a[2 * N + i] = 1.0f + (float)i / 1024.0f;
    const float p = a[2 * N + i] * a[2 * N + i], ulp = p < 2.0f ? 1.0f / 1024.0f : 2.0f / 1024.0f;   // exact, then to a half
    const float q = p / ulp;
    const int k = (int)q, up = q - (float)k > 0.5f || (q - (float)k == 0.5f && (k & 1));
    a[3 * N + i] = (float)(k + up) * ulp;
  }
  float *da, *df, *dh;
  DOUBLE *dd, *dg;
  cudaMalloc(&late.p, 16);
  cudaMalloc(&da, 4 * N * 4); cudaMalloc(&df, N * 4); cudaMalloc(&dh, N * 4); cudaMalloc(&dd, 2 * N * sizeof(DOUBLE)); cudaMalloc(&dg, N * sizeof(DOUBLE));
  cudaMemcpy(da, a.data(), 4 * N * 4, cudaMemcpyHostToDevice);
  cudaMemcpy(dd, d.data(), 2 * N * sizeof(DOUBLE), cudaMemcpyHostToDevice);
  sums<<<N / 256, 256>>>(da, dd, df, dg, dh);
  cudaMemcpy(f.data(), df, N * 4, cudaMemcpyDeviceToHost);
  cudaMemcpy(g.data(), dg, N * sizeof(DOUBLE), cudaMemcpyDeviceToHost);
  cudaMemcpy(h.data(), dh, N * 4, cudaMemcpyDeviceToHost);
  int wf = 0, wg = 0, wh = 0;
  for (int i = 0; i < N; i++) { wf += f[i] != 0.0f; wg += g[i] != 0.0; wh += h[i] != 0.0f; }
  std::printf("%s no contraction: %d floats, %d doubles, %d halves differ\n", wf + wg + wh || cudaGetLastError() != cudaSuccess ? "FAIL" : "ok  ", wf, wg, wh);
  return wf + wg + wh != 0;
}
