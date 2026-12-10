/* Runs dominated.cpp's kernel (lowered to PTX) on one block of 32 x BY threads: launch_dominated FILE.cubin KERNEL BY.
 * With BY = 4, out[x] must be 3 * in[x] + 3 (exit 0, 1 on a mismatch). Exit 3 when the kernel traps (BY = 5). */
#include <cuda_runtime.h>
#include <stdio.h>
#include <stdlib.h>

#define CK(x) do { cudaError_t e_ = (x); if (e_ != cudaSuccess) { \
  fprintf(stderr, "%s: %s\n", #x, cudaGetErrorString(e_)); return 2; } } while (0)

int main(int argc, char **argv) {
  if (argc != 4) { fprintf(stderr, "usage: %s FILE.cubin KERNEL BY\n", argv[0]); return 2; }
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
  static float hin[32], hout[32];
  for (int i = 0; i < 32; i++) hin[i] = 0.5f * (float)i;
  float *din, *dout;
  CK(cudaMalloc((void **)&din, sizeof hin));
  CK(cudaMalloc((void **)&dout, sizeof hout));
  CK(cudaMemcpy(din, hin, sizeof hin, cudaMemcpyHostToDevice));
  void *args[] = { &din, &dout };
  cudaLaunchConfig_t cfg = {0};
  cfg.gridDim = (dim3){1, 1, 1};
  cfg.blockDim = (dim3){32, (unsigned)atoi(argv[3]), 1};
  CK(cudaLaunchKernelExC(&cfg, (const void *)kernel, args));
  cudaError_t e = cudaDeviceSynchronize();
  if (e != cudaSuccess) {
    printf("dominated: the kernel stopped: %s\n", cudaGetErrorString(e));
    return 3;
  }
  CK(cudaMemcpy(hout, dout, sizeof hout, cudaMemcpyDeviceToHost));
  int bad = 0;
  for (int x = 0; x < 32; x++) bad += hout[x] != 3.0f * hin[x] + 3.0f;
  printf("dominated: 32 elements, %d mismatches\n", bad);
  return bad != 0;
}
