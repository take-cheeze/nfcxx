// __constant__ variables that kernels of several images read (tests/cuda/lto/run.sh gives each kernel its own): each image has a
// copy, and cudaMemcpyToSymbol writes them all. A null pointer is an initializer like another.
#include <cuda_runtime.h>
#include <stdio.h>
__constant__ int scale[2] = {3, 4};
static __constant__ const int *where = nullptr;
__constant__ int unread = 9;

__global__ void none(int *out) { if (threadIdx.x == 1) out[0] = 0; }   // an image without them
__global__ void one(int *out) { if (threadIdx.x == 0) out[0] = scale[0] * 10 + (where ? *where : 0); }
__global__ void two(int *out) { if (threadIdx.x == 0) out[1] = scale[1] * 10 + (where ? *where : 0); }

int main() {
  int *d = nullptr, h[3] = {0, 0, 5}, now[2] = {6, 7}, back[2] = {0, 0}, nine = 0, bad = 0;
  auto check = [&](const char *what, int got, int want) { if (got != want) { printf("%s: got %d, want %d\n", what, got, want); bad++; } };
  bad += cudaMalloc((void **)&d, sizeof h) != cudaSuccess;
  bad += cudaMemcpy(d, h, sizeof h, cudaMemcpyHostToDevice) != cudaSuccess;
  auto run = [&](int a, int b) {
    none<<<1, 1>>>(d);
    one<<<1, 1>>>(d);
    two<<<1, 1>>>(d);
    bad += cudaDeviceSynchronize() != cudaSuccess || cudaMemcpy(h, d, sizeof h, cudaMemcpyDeviceToHost) != cudaSuccess;
    check("one", h[0], a);
    check("two", h[1], b);
  };
  run(30, 40);
  const int *p = d + 2;
  bad += cudaMemcpyToSymbol(scale, now, sizeof now) != cudaSuccess || cudaMemcpyToSymbol(where, &p, sizeof p) != cudaSuccess;
  // (an image without the variable is not an error of the program's)
  check("the last error", cudaGetLastError(), cudaSuccess);
  run(65, 75);
  bad += cudaMemcpyFromSymbol(back, scale, sizeof back) != cudaSuccess || cudaMemcpyFromSymbol(&nine, unread, sizeof nine) != cudaSuccess;
  check("read back", back[1], 7);
  check("unread", nine, 9);
  puts(bad ? "consts: FAILED" : "consts: ok");
  return bad != 0;
}
