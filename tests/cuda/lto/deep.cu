// A unit of device functions only.
#include <cuda_runtime.h>
__device__ int deep(int x) { return x * 7; }
