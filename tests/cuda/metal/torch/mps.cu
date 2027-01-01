// a kernel of nfcxx on the memory of a PyTorch MPS tensor (mps.py)
#include <cuda_runtime.h>
#include "nfcxx_metal.h"

__global__ void axpy(float a, const float *x, float *y, int n) {
  for (int i = blockIdx.x * blockDim.x + threadIdx.x; i < n; i += gridDim.x * blockDim.x) y[i] += a * x[i];
}

extern "C" int nfcxx_axpy(float a, void *x_buffer, long x_offset, void *y_buffer, long y_offset, int n) {
  const float *x = static_cast<float *>(nfcxxMetalImportBuffer(x_buffer));
  float *y = static_cast<float *>(nfcxxMetalImportBuffer(y_buffer));
  if (!x || !y) return 1;
  axpy<<<8, 256>>>(a, x + x_offset, y + y_offset, n);
  return cudaDeviceSynchronize() != cudaSuccess;
}
