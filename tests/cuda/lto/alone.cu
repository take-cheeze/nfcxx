// Whole by itself; `unused` is for other units, and the device pass refuses it: the unit builds as without -flto.
#include <cuda_runtime.h>
int host_table[4];
__device__ int unused(int x) { return host_table[x]; }
__global__ void kalone(int *b, int n) {
  int i = threadIdx.x;
  if (i < n) b[i] = i + 9;
}
void run_lib(int *b, int n) { kalone<<<1, 64>>>(b, n); }
