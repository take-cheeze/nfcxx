#include <cuda_runtime.h>
#include "share.cuh"
__device__ int total;
__constant__ int weights[4] = {1, 2, 3, 4};
static __device__ int local = 2;
__device__ void add_total(int x) { total = total + x; }
__host__ __device__ int both_sides(int x) { return 2 * x + 1; }
__global__ void lib_kernel(int *out) {
  if (threadIdx.x != 0) return;
  add_total(weights[2]);
  out[0] = total;
  out[1] = local;
  out[2] = shared_inline;
}
void lib_run(int *d) { lib_kernel<<<1, 1>>>(d); }
int lib_local_set(int v) { return cudaMemcpyToSymbol(local, &v, sizeof v); }
