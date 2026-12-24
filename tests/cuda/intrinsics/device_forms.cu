// Device code forms that InstantGS's kernels use: bit-fields (signed, unsigned and bool), a function that returns bool, a
// bool as an index, 64-bit atomics, inline PTX of several lines, a loop with #pragma unroll as the body of an if without
// braces, kernels in a namespace that share a name with another function, a __constant__ variable that the host writes,
// and a constant object with a null pointer member.
#include <cuda_runtime.h>
#include <stdio.h>

struct Bits { unsigned a : 3; unsigned b : 13; int c : 5; bool d : 1; };
struct Emit { unsigned *out; int n; };

__constant__ int kScale[2];

static __device__ __noinline__ bool odd(int v) { return (v & 1) != 0; }
static __device__ unsigned mul_hi_lo(unsigned a, unsigned b) {
  unsigned r;
  asm("{\n\t.reg .u64 t;\n\tmul.wide.u32 t, %1, %2;\n\tcvt.u32.u64 %0, t;\n}" : "=r"(r) : "r"(a), "r"(b));
  return r;
}
static __device__ int emit(const Emit e, int v) { return e.out == nullptr ? e.n + v : -1; }

namespace forms {
__device__ int fill(int v) { return v * 3; }
__global__ void fill(int *out, unsigned long long *sum, unsigned long long *last) {
  const int i = threadIdx.x;
  Bits b;
  b.a = i; b.b = i * 37; b.c = i - 16; b.d = odd(i);
  int acc = 0;
  if (i > 3)
#pragma unroll 4
    for (int j = 0; j < 4; j++) acc += j * i;
  const int pick[2] = {10, 20};
  out[8 * i] = b.a;
  out[8 * i + 1] = b.b;
  out[8 * i + 2] = b.c;
  out[8 * i + 3] = b.d;
  out[8 * i + 4] = acc + pick[odd(i)];
  out[8 * i + 5] = (int)mul_hi_lo(i, 100000u);
  out[8 * i + 6] = kScale[i & 1] * fill(i);
  out[8 * i + 7] = emit(Emit{nullptr, 5}, i);
  atomicAdd(sum, 0x100000001ull * i);
  atomicExch(last, 0xabcdef0123456789ull);
}
}  // namespace forms

int main() {
  const int n = 32;
  int h[8 * n], *d, scale[2] = {7, -2};
  unsigned long long s[2] = {0, 0}, *ds;
  cudaMalloc((void **)&d, sizeof h);
  cudaMalloc((void **)&ds, sizeof s);
  cudaMemcpy(ds, s, sizeof s, cudaMemcpyHostToDevice);
  cudaMemcpyToSymbol(kScale, scale, sizeof scale);
  forms::fill<<<1, n>>>(d, ds, ds + 1);
  cudaMemcpy(h, d, sizeof h, cudaMemcpyDeviceToHost);
  cudaMemcpy(s, ds, sizeof s, cudaMemcpyDeviceToHost);
  int bad = 0;
  for (int i = 0; i < n; i++) {
    const int want[8] = {i & 7, (i * 37) & 0x1fff, i - 16, i & 1, (i > 3 ? 6 * i : 0) + (i & 1 ? 20 : 10),
                         i * 100000, scale[i & 1] * i * 3, 5 + i};
    for (int j = 0; j < 8; j++) bad += h[8 * i + j] != want[j];
  }
  bad += s[0] != 0x100000001ull * (n * (n - 1) / 2);
  bad += s[1] != 0xabcdef0123456789ull;
  printf("device forms: %s, %d mismatches\n", cudaGetErrorString(cudaGetLastError()), bad);
  return bad != 0;
}
