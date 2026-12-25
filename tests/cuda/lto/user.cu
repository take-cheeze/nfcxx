// Whole by itself, with the program's main (for alone.cu).
#include <cuda_runtime.h>
#include <stdio.h>
__global__ void kuser(int *b, int n) { if (threadIdx.x < n) b[threadIdx.x] = 3; }
void run_lib(int *b, int n);
int main() { int b[1]; kuser<<<1, 64>>>(b, 1); run_lib(b, 1); puts("done"); }
