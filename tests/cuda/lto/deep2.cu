// A second definition of deep: a call from another unit is ambiguous.
#include <cuda_runtime.h>
__device__ int deep(int x) { return x * 8; }
