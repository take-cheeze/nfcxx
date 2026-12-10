// A kernel whose local array lives in registers after the device passes (a helper fills it through a pointer, as
// llama.cpp's dequantize_V fills flash_attn_ext_vec's tmp): the frame pointer only feeds address computations nothing
// reads, so the kernel has no local depot (NFCXX_CUDA_DEAD_FRAME; =0 keeps it). The results are the host's both ways.
#include <cuda_runtime.h>
#include <stdio.h>

typedef void (*fill_t)(const float *, float *, int);
static __device__ void fill2(const float *src, float *dst, int i) {
  dst[0] = src[i];
  dst[1] = src[i + 1] * 2.0f;
}

__global__ void framek(const float *src, float *out) {
  constexpr fill_t fill = fill2;
  float t[2];
  fill(src, t, 2 * threadIdx.x);
  out[threadIdx.x] = t[0] + t[1];
}

int main() {
  const int n = 64;
  float hs[2 * n], ho[n];
  for (int i = 0; i < 2 * n; i++) hs[i] = (float)(i % 7) - 3.0f;
  float *ds, *dout;
  cudaMalloc((void **)&ds, sizeof hs); cudaMalloc((void **)&dout, sizeof ho);
  cudaMemcpy(ds, hs, sizeof hs, cudaMemcpyHostToDevice);
  framek<<<1, n>>>(ds, dout);
  cudaError_t e = cudaDeviceSynchronize();
  cudaMemcpy(ho, dout, sizeof ho, cudaMemcpyDeviceToHost);
  int bad = 0;
  for (int i = 0; i < n; i++) bad += ho[i] != hs[2 * i] + 2.0f * hs[2 * i + 1];
  printf("frame: %s, %d mismatches\n", cudaGetErrorString(e), bad);
  return 0;
}
