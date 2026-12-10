/* Runs hoist.cpp's kernel (lowered to PTX) on one block of 32 threads: launch_hoist FILE.cubin KERNEL MODE N. MODE ok:
 * x is 32 * N floats and out[t] must be the sum of column t (exit 0, 1 on a mismatch); MODE null: x is null. Exit 3 when
 * the kernel traps (a launch error after the run). */
#include <cuda_runtime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CK(x) do { cudaError_t e_ = (x); if (e_ != cudaSuccess) { \
  fprintf(stderr, "%s: %s\n", #x, cudaGetErrorString(e_)); return 2; } } while (0)

int main(int argc, char **argv) {
  if (argc != 5) { fprintf(stderr, "usage: %s FILE.cubin KERNEL ok|null N\n", argv[0]); return 2; }
  FILE *f = fopen(argv[1], "rb");
  if (!f) { perror(argv[1]); return 2; }
  static char img[1 << 20];
  size_t len = fread(img, 1, sizeof img, f);
  fclose(f);
  if (len == 0 || len == sizeof img) { fprintf(stderr, "bad cubin size %zu\n", len); return 2; }
  cudaLibrary_t lib;
  cudaKernel_t kernel;
  CK(cudaLibraryLoadData(&lib, img, NULL, NULL, 0, NULL, NULL, 0));
  CK(cudaLibraryGetKernel(&kernel, lib, argv[2]));

  int n = atoi(argv[4]);
  static float hx[32 * 64], hout[32];
  if (n < 0 || n > 64) { fprintf(stderr, "N must be 0..64\n"); return 2; }
  for (int i = 0; i < 32 * n; i++) hx[i] = (float)(i % 7) + 0.25f;
  float *dx = NULL, *dout;
  if (strcmp(argv[3], "ok") == 0) {
    CK(cudaMalloc((void **)&dx, sizeof hx));
    CK(cudaMemcpy(dx, hx, sizeof hx, cudaMemcpyHostToDevice));
  }
  CK(cudaMalloc((void **)&dout, sizeof hout));
  CK(cudaMemset(dout, 0xff, sizeof hout));
  void *args[] = { &dx, &dout, &n };
  cudaLaunchConfig_t cfg = {0};
  cfg.gridDim = (dim3){1, 1, 1};
  cfg.blockDim = (dim3){32, 1, 1};
  CK(cudaLaunchKernelExC(&cfg, (const void *)kernel, args));
  cudaError_t e = cudaDeviceSynchronize();
  if (e != cudaSuccess) {
    printf("hoist: the kernel stopped: %s\n", cudaGetErrorString(e));
    return 3;
  }
  CK(cudaMemcpy(hout, dout, sizeof hout, cudaMemcpyDeviceToHost));
  int bad = 0;
  for (int t = 0; t < 32; t++) {
    float s = 0.0f;
    if (dx)
      for (int i = 0; i < n; i++) s += hx[i * 32 + t];
    bad += hout[t] != s;
  }
  printf("hoist: 32 sums, %d mismatches\n", bad);
  return bad != 0;
}
