/* Runs branch_facts.cpp's kernel (lowered to PTX) on one block of BX x BY threads: launch_bfacts FILE.cubin KERNEL BX BY.
 * With 32 x 4 threads out[0] must be in[0] + (in[0] + in[16]) + in[63] and out[1 + t] = in[t] for t < 64 (exit 0, 1 on
 * a mismatch). Exit 3 when the kernel traps (a launch error after the run): the 64 x 2 block reads red[x] with x >= 32. */
#include <cuda_runtime.h>
#include <stdio.h>
#include <stdlib.h>

#define CK(x) do { cudaError_t e_ = (x); if (e_ != cudaSuccess) { \
  fprintf(stderr, "%s: %s\n", #x, cudaGetErrorString(e_)); return 2; } } while (0)

int main(int argc, char **argv) {
  if (argc != 5) { fprintf(stderr, "usage: %s FILE.cubin KERNEL BX BY\n", argv[0]); return 2; }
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

  enum { N = 256 };
  static float hin[N], hout[N];
  for (int i = 0; i < N; i++) hin[i] = 0.5f * (float)i + 1.0f;
  float *din, *dout;
  int n = 2;
  CK(cudaMalloc((void **)&din, sizeof hin));
  CK(cudaMalloc((void **)&dout, sizeof hout));
  CK(cudaMemcpy(din, hin, sizeof hin, cudaMemcpyHostToDevice));
  CK(cudaMemset(dout, 0, sizeof hout));

  void *args[] = { &din, &dout, &n };
  cudaLaunchConfig_t cfg = {0};
  cfg.gridDim = (dim3){1, 1, 1};
  cfg.blockDim = (dim3){(unsigned)atoi(argv[3]), (unsigned)atoi(argv[4]), 1};
  CK(cudaLaunchKernelExC(&cfg, (const void *)kernel, args));
  cudaError_t e = cudaDeviceSynchronize();
  if (e != cudaSuccess) {
    printf("branch facts: the kernel stopped: %s\n", cudaGetErrorString(e));
    return 3;
  }
  CK(cudaMemcpy(hout, dout, sizeof hout, cudaMemcpyDeviceToHost));
  int bad = hout[0] != hin[0] + (hin[0] + hin[16]) + hin[63];
  for (int t = 0; t < 64; t++) bad += hout[1 + t] != hin[t];
  printf("branch facts: 65 elements, %d mismatches\n", bad);
  return bad != 0;
}
