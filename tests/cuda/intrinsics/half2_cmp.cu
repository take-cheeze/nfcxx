// The packed half2 comparisons (__hgt2_mask, __hlt2_mask: all ones in each lane where it holds) and h2rcp (the
// approximate reciprocal of each lane, within 2^-9 relative).
#include <cuda_runtime.h>
#include <cuda_fp16.h>
#include <stdio.h>
#include <math.h>

__global__ void k(const float *a, const float *b, unsigned *gt, unsigned *lt, float *r) {
  const int i = threadIdx.x;
  const __half2 x = __floats2half2_rn(a[2 * i], a[2 * i + 1]), y = __floats2half2_rn(b[2 * i], b[2 * i + 1]);
  gt[i] = __hgt2_mask(x, y);
  lt[i] = __hlt2_mask(x, y);
  const __half2 q = h2rcp(x);
  r[2 * i] = __low2float(q);
  r[2 * i + 1] = __high2float(q);
}

int main() {
  const int n = 64;
  float a[2 * n], b[2 * n], r[2 * n];
  unsigned gt[n], lt[n];
  for (int i = 0; i < 2 * n; i++) { a[i] = (i % 7 + 1) * (i & 1 ? 0.5f : -0.5f); b[i] = (i % 5 - 2) * 0.5f; }
  float *da, *db, *dr;
  unsigned *dg, *dl;
  cudaMalloc((void **)&da, sizeof a); cudaMalloc((void **)&db, sizeof b); cudaMalloc((void **)&dr, sizeof r);
  cudaMalloc((void **)&dg, sizeof gt); cudaMalloc((void **)&dl, sizeof lt);
  cudaMemcpy(da, a, sizeof a, cudaMemcpyHostToDevice);
  cudaMemcpy(db, b, sizeof b, cudaMemcpyHostToDevice);
  k<<<1, n>>>(da, db, dg, dl, dr);
  cudaMemcpy(gt, dg, sizeof gt, cudaMemcpyDeviceToHost);
  cudaMemcpy(lt, dl, sizeof lt, cudaMemcpyDeviceToHost);
  cudaMemcpy(r, dr, sizeof r, cudaMemcpyDeviceToHost);
  int bad = 0;
  for (int i = 0; i < n; i++) {
    unsigned g = 0, l = 0;
    for (int j = 0; j < 2; j++) {
      if (a[2 * i + j] > b[2 * i + j]) g |= 0xffffu << (16 * j);
      if (a[2 * i + j] < b[2 * i + j]) l |= 0xffffu << (16 * j);
      const float want = 1.0f / a[2 * i + j];
      if (!(fabsf(r[2 * i + j] - want) <= fabsf(want) / 512)) bad++;
    }
    bad += (gt[i] != g) + (lt[i] != l);
  }
  printf("half2 cmp: %s, %d mismatches\n", cudaGetErrorString(cudaGetLastError()), bad);
  return bad != 0;
}
