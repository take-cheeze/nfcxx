// Element addresses from signed arithmetic that does not overflow (NFCXX_CUDA_NSW, docs/notes/gpu.md "Element addresses
// as sums"): flash_attn_ext_vec's row addresses (r + c) * nb in an unrolled loop, r from the thread's unsigned index
// (threadIdx.y * 32 + (threadIdx.x & ~7), whose range keeps the sum exact), mul_mat_vec_q's x[off + i] and x[off + i + 1]
// in a strided loop, and an index minus a constant. The results are the host's, with the marks and without them.
#include <cuda_runtime.h>
#include <stdio.h>

__global__ void rows(const char *K, int nb, float *out) {
  const int r = threadIdx.y * 32 + (threadIdx.x & ~7);
  float s = 0;
#pragma unroll
  for (int c = 0; c < 8; ++c) {
    const int *row = (const int *)(K + (r + c) * nb);
    s += row[threadIdx.x & 7] * (c + 1);
  }
  out[threadIdx.y * 32 + threadIdx.x] = s;
}

__global__ void pairs(const int *x, int *out, int off, int n) {
  for (int i = threadIdx.x; i < n; i += 64) out[i] = x[off + i] + 2 * x[off + i + 1] - x[off + i - 1];
}

int main() {
  const int nb = 72, nrows = 64 + 8, n = 1000, off = 5;
  static char hk[nrows * nb];
  for (int i = 0; i < nrows * nb / 4; i++) ((int *)hk)[i] = i * 7 % 101 - 50;
  static int hx[n + 8];
  for (int i = 0; i < n + 8; i++) hx[i] = i * i % 97 - 40;
  char *dk; float *dout; int *dx, *dp;
  cudaMalloc((void **)&dk, sizeof hk); cudaMalloc((void **)&dout, 64 * sizeof(float));
  cudaMalloc((void **)&dx, sizeof hx); cudaMalloc((void **)&dp, n * sizeof(int));
  cudaMemcpy(dk, hk, sizeof hk, cudaMemcpyHostToDevice);
  cudaMemcpy(dx, hx, sizeof hx, cudaMemcpyHostToDevice);
  rows<<<1, dim3(32, 2)>>>(dk, nb, dout);
  pairs<<<1, 64>>>(dx, dp, off, n);
  cudaError_t e = cudaDeviceSynchronize();
  float hout[64]; int hp[n];
  cudaMemcpy(hout, dout, sizeof hout, cudaMemcpyDeviceToHost);
  cudaMemcpy(hp, dp, sizeof hp, cudaMemcpyDeviceToHost);
  int bad = 0;
  for (int y = 0; y < 2; y++)
    for (int x = 0; x < 32; x++) {
      const int r = y * 32 + (x & ~7);
      float s = 0;
      for (int c = 0; c < 8; c++) s += ((const int *)(hk + (r + c) * nb))[x & 7] * (c + 1);
      bad += hout[y * 32 + x] != s;
    }
  for (int i = 0; i < n; i++) bad += hp[i] != hx[off + i] + 2 * hx[off + i + 1] - hx[off + i - 1];
  printf("rows: %s, %d mismatches\n", cudaGetErrorString(e), bad);
  return 0;
}
