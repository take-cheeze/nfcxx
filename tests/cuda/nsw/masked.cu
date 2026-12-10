// An element address made inside an if, again in each unrolled copy (NFCXX_CUDA_HOIST_PARTS=1, docs/notes/gpu.md
// "Element addresses as sums"): flash_attn_ext_vec reads its mask row m[i + k] behind `if (mask)` in each of 8 unrolled
// copies. With the hoist, the 64-bit part m + i * 4 made in the first copy's branch moves up before that if, so the
// other copies reuse it (their loads are that register plus 4 * k). The results are the host's with a mask and without
// one (the branches not taken), with the hoist and without it (the default).
#include <cuda_runtime.h>
#include <stdio.h>

__global__ void masked(const float *mask, float slope, float *out) {
  const float *m = mask + blockIdx.x * 64;
  const int i = threadIdx.y * 32 + (threadIdx.x & ~7);
  float s = 0;
#pragma unroll
  for (int k = 0; k < 8; ++k) {
    float v = (float)(k + threadIdx.x);
    if (mask) v += slope * m[i + k];
    s += v * (k + 1);
  }
  out[blockIdx.x * 64 + threadIdx.y * 32 + threadIdx.x] = s;
}

int main() {
  const int nblk = 3, nm = nblk * 64 + 8;
  static float hm[nm];
  for (int j = 0; j < nm; j++) hm[j] = (float)(j * 13 % 29) - 14.0f;
  float *dm, *dout;
  cudaMalloc((void **)&dm, sizeof hm); cudaMalloc((void **)&dout, nblk * 64 * sizeof(float));
  cudaMemcpy(dm, hm, sizeof hm, cudaMemcpyHostToDevice);
  int bad = 0;
  cudaError_t e = cudaSuccess;
  for (int with = 0; with < 2; with++) {
    masked<<<nblk, dim3(32, 2)>>>(with ? dm : nullptr, 0.5f, dout);
    e = cudaDeviceSynchronize();
    if (e != cudaSuccess) break;
    static float hout[nblk * 64];
    cudaMemcpy(hout, dout, sizeof hout, cudaMemcpyDeviceToHost);
    for (int b = 0; b < nblk; b++)
      for (int y = 0; y < 2; y++)
        for (int x = 0; x < 32; x++) {
          const int i = y * 32 + (x & ~7);
          float s = 0;
          for (int k = 0; k < 8; k++) {
            float v = (float)(k + x);
            if (with) v += 0.5f * hm[b * 64 + i + k];
            s += v * (k + 1);
          }
          bad += hout[b * 64 + y * 32 + x] != s;
        }
  }
  printf("masked: %s, %d mismatches\n", cudaGetErrorString(e), bad);
  return 0;
}
