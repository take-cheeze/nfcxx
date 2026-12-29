// 64-bit and and or whose result is not read; sinf, cosf (a function in double in device code, which Metal's emitter replaces) and the comparisons of half2
#include <cuda_fp16.h>
#include <cuda_runtime.h>
#include <cmath>
#include <cstdio>
#include <vector>

__global__ void trig(const float *x, float *s, float *c, unsigned *m) {
  const int i = threadIdx.x;
  s[i] = sinf(x[i]);
  c[i] = cosf(x[i]);
  const half2 a = __floats2half2_rn(x[i], -x[i]), b = __floats2half2_rn(1.0f, 1.0f);
  m[i] = __hlt2_mask(a, b);
}

__global__ void bits(unsigned long long *w) {
  atomicOr(w, 1ull << (threadIdx.x % 64));
  atomicAnd(w + 1, ~(1ull << (threadIdx.x % 64)));
}

int main() {
  const int N = 256;
  std::vector<float> x(N), s(N), c(N);
  std::vector<unsigned> m(N);
  for (int i = 0; i < N; ++i) x[i] = (i - 128) * 0.125f;
  float *dx, *ds, *dc;
  unsigned *dm;
  cudaMalloc(&dx, N * 4); cudaMalloc(&ds, N * 4); cudaMalloc(&dc, N * 4); cudaMalloc(&dm, N * 4);
  cudaMemcpy(dx, x.data(), N * 4, cudaMemcpyHostToDevice);
  trig<<<1, N>>>(dx, ds, dc, dm);
  cudaMemcpy(s.data(), ds, N * 4, cudaMemcpyDeviceToHost);
  cudaMemcpy(c.data(), dc, N * 4, cudaMemcpyDeviceToHost);
  cudaMemcpy(m.data(), dm, N * 4, cudaMemcpyDeviceToHost);
  int wrong = 0;
  for (int i = 0; i < N; ++i) {
    const unsigned want = (x[i] < 1.0f ? 0xffffu : 0u) | (-x[i] < 1.0f ? 0xffff0000u : 0u);
    wrong += std::fabs(s[i] - std::sin(x[i])) > 1e-5f || std::fabs(c[i] - std::cos(x[i])) > 1e-5f || m[i] != want;
  }
  unsigned long long w[3] = {0, ~0ull, 5}, *dw;
  cudaMalloc(&dw, sizeof w);
  cudaMemcpy(dw, w, sizeof w, cudaMemcpyHostToDevice);
  bits<<<1, 63>>>(dw);
  cudaMemcpy(w, dw, sizeof w, cudaMemcpyDeviceToHost);
  wrong += w[0] != ~0ull >> 1;
  wrong += w[1] != 1ull << 63;
  const bool ok = wrong == 0 && cudaGetLastError() == cudaSuccess;
  std::printf("%s trig, half2 comparisons and 64-bit bit operations: %d wrong\n", ok ? "ok  " : "FAIL", wrong);
  return ok ? 0 : 1;
}
