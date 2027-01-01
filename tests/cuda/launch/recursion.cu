// Recursion in device code on a GPU: a self-recursive function, a mutual recursion, and a tree walk whose frames each hold
// a local array. The same functions run on the host for the expected values. (tests/gpu/run_recursion.sh checks recursion
// on the PTX interpreter, without a GPU.) With -DMUTANT the kernel's parity term is off by one element.
#include <cstdio>
#include <cuda_runtime.h>

__host__ __device__ __noinline__ long long fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
__host__ __device__ bool is_odd(int n);
__host__ __device__ bool is_even(int n) { return n == 0 ? true : is_odd(n - 1); }
__host__ __device__ bool is_odd(int n) { return n == 0 ? false : is_even(n - 1); }

struct Node {
  int left, right, v;
};
__host__ __device__ int walk(const Node *t, int i, int depth) {
  if (i < 0) return 0;
  int tmp[4];
  for (int k = 0; k < 4; k++) tmp[k] = t[i].v + k * depth;
  const int l = walk(t, t[i].left, depth + 1), r = walk(t, t[i].right, depth + 1);
  return l + r + tmp[depth & 3];
}

__host__ __device__ long long value(const Node *t, int i, int shift) {
  return fib(i % 18) * 1000000 + walk(t, 0, 0) * 10 + is_even(i % 50) * 2 + is_odd(i % 7 + shift);
}

__global__ void k(long long *out, const Node *t, int n) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
#ifdef MUTANT
  if (i < n) out[i] = value(t, i, 1);
#else
  if (i < n) out[i] = value(t, i, 0);
#endif
}

int main() {
  const int n = 100000, nodes = 1023;   // a complete tree, 10 levels deep
  static Node tree[nodes];
  for (int i = 0; i < nodes; i++) tree[i] = {2 * i + 1 < nodes ? 2 * i + 1 : -1, 2 * i + 2 < nodes ? 2 * i + 2 : -1, i % 13};
  Node *dt;
  long long *d, *h = new long long[n];
  cudaMalloc(&dt, sizeof(tree));
  cudaMalloc(&d, n * sizeof(long long));
  cudaMemcpy(dt, tree, sizeof(tree), cudaMemcpyHostToDevice);
  k<<<(n + 255) / 256, 256>>>(d, dt, n);
  const cudaError_t e = cudaDeviceSynchronize();
  cudaMemcpy(h, d, n * sizeof(long long), cudaMemcpyDeviceToHost);
  int wrong = 0;
  for (int i = 0; i < n; i++) wrong += h[i] != value(tree, i, 0);
  std::printf("recursion: %s, %d mismatches\n", cudaGetErrorString(e), wrong);
  return wrong != 0;
}
