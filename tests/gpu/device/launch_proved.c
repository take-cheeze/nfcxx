/* Runs proved.cpp's kernel (lowered to PTX) on one block of BX x BY threads: launch_proved FILE.cubin KERNEL BX BY.
 * With 32 x 4 threads out[t] must equal in[127 - t] (exit 0, 1 on a mismatch). Exit 3 when the kernel traps (a launch
 * error after the run): the 16 x 8 block fails the kernel's __builtin_assume(tid < 128), which must trap. */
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
  CK(cudaMalloc((void **)&din, sizeof hin));
  CK(cudaMalloc((void **)&dout, sizeof hout));
  CK(cudaMemcpy(din, hin, sizeof hin, cudaMemcpyHostToDevice));
  CK(cudaMemset(dout, 0, sizeof hout));

  void *args[] = { &din, &dout };
  cudaLaunchConfig_t cfg = {0};
  cfg.gridDim = (dim3){1, 1, 1};
  cfg.blockDim = (dim3){(unsigned)atoi(argv[3]), (unsigned)atoi(argv[4]), 1};
  CK(cudaLaunchKernelExC(&cfg, (const void *)kernel, args));
  cudaError_t e = cudaDeviceSynchronize();
  if (e != cudaSuccess) {
    printf("proved: the kernel stopped: %s\n", cudaGetErrorString(e));
    return 3;
  }
  CK(cudaMemcpy(hout, dout, sizeof hout, cudaMemcpyDeviceToHost));
  int bad = 0;
  for (int t = 0; t < 128; t++) bad += hout[t] != hin[127 - t];
  printf("proved: 128 elements, %d mismatches\n", bad);
  return bad != 0;
}
