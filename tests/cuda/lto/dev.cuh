// Shared by the units: device functions of other units, a strong function and a kernel that every unit has its own copy of.
#pragma once
#ifndef OWN
#define OWN 0
#endif
__device__ int scale(int x, int k);         // lib.cu
extern __device__ int chain(int x);         // lib.cu, which calls deep.cu
__device__ inline int twice(int x) { return 2 * x; }
__device__ int own(int x) { return x + OWN; }   // strong, in each unit: each uses its own (no -flto: separate programs)
__global__ void both(int *b, int n) {
  int i = threadIdx.x;
  if (i < n) b[i] = own(1000);
}
