// tanhf under -use_fast_math (NFCXX_CUDA_FAST_MATH=1, as tests/llamacpp/cuda/build.sh and llama.cpp's CMake build): the
// prelude's tanhf is tanh.approx.f32 (MUFU.TANH, as nvcc's), not the double-precision expm1 of the default build. Checked
// on 2^16 arguments in [-12, 12] against the double tanh: relative error within 2^-10 (the instruction's bound is
// 2^-10.987), +-inf give +-1 and NaN gives NaN.
#include <cuda_runtime.h>
#include <math.h>
#include <stdio.h>

enum { N = 1 << 16, NS = 3 };

__global__ void ktanh(const float *x, float *t, int n) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i < n) t[i] = tanhf(x[i]);
}

int main(void) {
  static float hx[N + NS], ht[N + NS];
  for (int i = 0; i < N; i++) hx[i] = -12.0f + 24.0f * (float)i / (float)N;
  hx[N] = INFINITY; hx[N + 1] = -INFINITY; hx[N + 2] = NAN;
  float *dx, *dt;
  cudaMalloc((void **)&dx, sizeof hx);
  cudaMalloc((void **)&dt, sizeof ht);
  cudaMemcpy(dx, hx, sizeof hx, cudaMemcpyHostToDevice);
  ktanh<<<(N + NS + 255) / 256, 256>>>(dx, dt, N + NS);
  cudaError_t e = cudaDeviceSynchronize();
  cudaMemcpy(ht, dt, sizeof ht, cudaMemcpyDeviceToHost);
  int bad = 0;
  for (int i = 0; i < N; i++) {
    double r = tanh((double)hx[i]);
    if (fabs((double)ht[i] - r) > ldexp(fabs(r), -10)) { bad++; if (bad < 8) printf("  x=%g: got %.9g want %.9g\n", hx[i], ht[i], r); }
  }
  bad += ht[N] != 1.0f;
  bad += ht[N + 1] != -1.0f;
  bad += ht[N + 2] == ht[N + 2];
  printf("tanh fast: %s, %d mismatches\n", e == cudaSuccess ? "no error" : cudaGetErrorString(e), bad);
  return bad != 0;
}
