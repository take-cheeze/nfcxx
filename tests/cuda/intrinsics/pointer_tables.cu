// Constant tables with addresses in them, in device code: an array of string pointers, a table of structs with a name and
// a number, and the same in a template (whose strings are constants of the instance, shared between instances). The host
// runs the same functions for the expected values. With -DMUTANT the device reads the next entry.
#include <cstdio>
#include <cuda_runtime.h>

struct Reg {
  const char *name;
  int code;
};

__host__ __device__ int hash(const char *s) {
  int h = 7;
  for (int i = 0; s[i]; i++) h = h * 31 + s[i];
  return h;
}

__host__ __device__ int by_name(int r) {
  static const char *R64[8] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi"};
  return hash(R64[r & 7]);
}

__host__ __device__ int by_struct(int r) {
  static const Reg regs[4] = {{"eax", 0}, {"r10d", 10}, {nullptr, -1}, {"xmm15", 31}};
  const Reg &g = regs[r & 3];
  return g.name ? hash(g.name) * 64 + g.code : g.code;
}

template <int Base> struct Names {
  __host__ __device__ static int of(int r) {
    static const char *t[3] = {"al", "r8b", "spl"};
    return hash(t[r % 3] + (r % 3 == 1 ? 1 : 0)) + Base;   // "8b" from the middle of a string too
  }
};

__host__ __device__ int value(int i) { return by_name(i) ^ by_struct(i) * 3 ^ Names<5>::of(i) * 7 ^ Names<900>::of(i + 1); }

__global__ void k(int *out, int n) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
#ifdef MUTANT
  if (i < n) out[i] = value(i + 1);
#else
  if (i < n) out[i] = value(i);
#endif
}

int main() {
  const int n = 1000;
  int *d, h[n];
  cudaMalloc(&d, sizeof h);
  k<<<(n + 127) / 128, 128>>>(d, n);
  const cudaError_t e = cudaDeviceSynchronize();
  cudaMemcpy(h, d, sizeof h, cudaMemcpyDeviceToHost);
  int wrong = 0;
  for (int i = 0; i < n; i++) wrong += h[i] != value(i);
  printf("pointer tables: %s, %d mismatches\n", cudaGetErrorString(e), wrong);
  return wrong != 0;
}
