// Kernels in a namespace (named and anonymous), and one that shares its name with a device function: each has a C name of
// its own in the device unit. The __constant__ variable that the host writes keeps one symbol in both units.
#include <cuda_runtime.h>
__constant__ int factor;
namespace a {
__global__ void run(int *p) { p[0] = factor; }
namespace {
__global__ void hidden(int *p) { p[0] = 2; }
}
}
__device__ int twice(int v) { return 2 * v; }
__global__ void twice(int *p, int n) { p[0] = twice(n); }
void go(int *p, int f) {
  cudaMemcpyToSymbol(factor, &f, sizeof f);
  a::run<<<1, 1>>>(p);
  twice<<<1, 1>>>(p, 3);
}
namespace a { void go2(int *p) { hidden<<<1, 1>>>(p); } }
