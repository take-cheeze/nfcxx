// A launch of a choice that is not between two kernels by name is still refused.
#include <cuda_runtime.h>

__global__ void k_one(int *out) { out[0] = 1; }

static void (*pick())(int *) { return k_one; }

void go(int *d, bool first) {
  (first ? pick() : k_one)<<<1, 1>>>(d);
}
