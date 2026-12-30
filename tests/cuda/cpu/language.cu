// What device code may use on a processor besides a GPU's subset: printf, calls through pointers to functions, variable-length
// arrays, bit-fields.
#include <cuda_runtime.h>
#include <stdio.h>

struct Bits { unsigned a : 3; unsigned b : 13; int c : 7; unsigned d : 9; };
__device__ int twice(int x) { return 2 * x; }
__device__ int plus7(int x) { return x + 7; }
__device__ int apply(int (*f)(int), int x) { return f(x); }

__global__ void k_printf(int n, float f, long big) {
  if (threadIdx.x < n) printf("thread %d value %.2f big %ld %5s|%-4u|%c 100%%\n", (int)threadIdx.x, f, big + threadIdx.x, "str", 7u, 'x');
}
__global__ void k_bits(Bits *p, int n) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i < n) { Bits b = p[i]; b.a = b.a + 1; b.b = b.b * 3; b.c = -b.c; b.d ^= 0x155; p[i] = b; }
}
__global__ void k_fn(int *p, int n) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  int (*f)(int) = (i & 1) ? twice : plus7;
  if (i < n) p[i] = apply(f, p[i]) + f(1);
}
__global__ void k_vla(int *p, int n, int m) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  int t[m + (i & 3)];
  for (int k = 0; k < m; k++) t[k] = k * i;
  __syncthreads();   // (the arrays are on stacks of the threads' own)
  int s = 0;
  for (int k = 0; k < m; k++) s += t[m - 1 - k] * (k + 1);
  if (i < n) p[i] = s;
}

int main() {
  const int n = 1000;
  int wrong = 0;
  k_printf<<<1, 4>>>(3, 1.5f, 5000000000L);
  cudaDeviceSynchronize();
  Bits *b, hb[n];
  int *v, hv[n];
  cudaMalloc(&b, n * sizeof(Bits));
  cudaMalloc(&v, n * sizeof(int));
  for (int i = 0; i < n; i++) hb[i].a = i, hb[i].b = i * 5, hb[i].c = i % 100 - 50, hb[i].d = i;
  cudaMemcpy(b, hb, sizeof hb, cudaMemcpyHostToDevice);
  k_bits<<<(n + 63) / 64, 64>>>(b, n);
  cudaMemcpy(hb, b, sizeof hb, cudaMemcpyDeviceToHost);
  for (int i = 0; i < n; i++) {
    Bits w;
    w.a = i, w.b = i * 5, w.c = i % 100 - 50, w.d = i;
    w.a = w.a + 1, w.b = w.b * 3, w.c = -w.c, w.d ^= 0x155;
    wrong += hb[i].a != w.a || hb[i].b != w.b || hb[i].c != w.c || hb[i].d != w.d;
  }
  for (int i = 0; i < n; i++) hv[i] = i;
  cudaMemcpy(v, hv, sizeof hv, cudaMemcpyHostToDevice);
  k_fn<<<(n + 63) / 64, 64>>>(v, n);
  cudaMemcpy(hv, v, sizeof hv, cudaMemcpyDeviceToHost);
  for (int i = 0; i < n; i++) wrong += hv[i] != ((i & 1) ? 2 * i + 2 : i + 7 + 8);
  k_vla<<<(n + 63) / 64, 64>>>(v, n, 37);
  cudaMemcpy(hv, v, sizeof hv, cudaMemcpyDeviceToHost);
  for (int i = 0; i < n; i++) {
    int s = 0;
    for (int k = 0; k < 37; k++) s += (36 - k) * i * (k + 1);
    wrong += hv[i] != s;
  }
  printf("language: %d wrong\n", wrong);
  return wrong != 0;
}
