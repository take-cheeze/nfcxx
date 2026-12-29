// Halves on a processor (NFCXX_CUDA_TARGET=cpu and hexagon, docs/notes/cuda-cpu.md): the operations of cuda_fp16.h on values
// of every kind (zeros, tiny ones, infinities, NaN), through registers, a slot of several values, masks, a shuffle and a
// tensor-core product. The program prints a hash of what the kernel wrote. tests/cuda/cpu/run.sh and tests/cuda/hexagon/run.sh
// build it with the halves' floats kept beside their bits (the default), with bits only (NFCXX_CPU_HALF_FLOATS=0) and, on a
// host, with the conversion in software (NFCXX_CPU_NATIVE_HALF=0): the hashes are the same. A NaN is hashed as one value: which
// of two NaN operands an operation gives (their signs may differ) is the C compiler's choice of instruction.
#include <cuda_runtime.h>
#include <cuda_fp16.h>
#include <cstdio>
#include <vector>

constexpr int kBlocks = 32, kThreads = 64, N = kBlocks * kThreads, kRounds = 6;

__device__ __forceinline__ unsigned bitsOf(const __half2 h) { return *reinterpret_cast<const unsigned *>(&h); }
__device__ __forceinline__ __half2 halvesOf(const unsigned b) { return *reinterpret_cast<const __half2 *>(&b); }
__device__ __forceinline__ unsigned mix(const unsigned h, const unsigned v) { return (h ^ v) * 16777619u + (h >> 13); }
__device__ __forceinline__ unsigned oneNaN(const unsigned v) { return (v & 0x7c00u) == 0x7c00u && (v & 0x3ffu) ? 0x7e00u : v & 0xffffu; }
__device__ __forceinline__ unsigned mixh(const unsigned h, const __half2 v) { return mix(h, oneNaN(bitsOf(v)) | oneNaN(bitsOf(v) >> 16) << 16); }
__device__ __forceinline__ unsigned mixf(const unsigned h, const float v) { return mix(h, v != v ? 0x7fc00000u : *reinterpret_cast<const unsigned *>(&v)); }
__device__ __forceinline__ __half2 exp2Halves(const __half2 x) {
  unsigned r;
  asm("ex2.approx.f16x2 %0, %1;" : "=r"(r) : "r"(bitsOf(x)));
  return halvesOf(r);
}
__device__ __forceinline__ void product(float (&c)[4], const unsigned a0, const unsigned a1, const unsigned b) {
  asm volatile("mma.sync.aligned.m16n8k8.row.col.f32.f16.f16.f32 {%0, %1, %2, %3}, {%4, %5}, {%6}, {%7, %7, %7, %7};"
               : "=f"(c[0]), "=f"(c[1]), "=f"(c[2]), "=f"(c[3]) : "r"(a0), "r"(a1), "r"(b), "f"(0.0f));
}

__global__ void halves(const unsigned *a, const unsigned *b, const float *f, unsigned *out, unsigned *fused) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  const __half2 x = halvesOf(a[i]), y = halvesOf(b[i]);
  const __half2 one = __float2half2_rn(1.0f), tiny = __float2half2_rn(1.5e-5f);
  __half2 state[4];   // a slot of several values, each at a constant place
  #pragma unroll
  for (int k = 0; k < 4; k++) state[k] = __hmul2(x, __float2half2_rn(0.25f * (float)(k + 1)));
  __half2 walk[4];    // and one whose place is not constant
  for (int k = 0; k < 4; k++) walk[k] = __hadd2(y, __float2half2_rn((float)k));
  unsigned h = 2166136261u, g = 2166136261u;
  __half2 acc = x;
  for (int r = 0; r < kRounds; r++) {
    const __half2 p = __hfma2(acc, y, state[0]), q = __hsub2(__hmul2(p, tiny), state[1]);
    const unsigned keep = __hlt2_mask(__habs2(p), __hmax2(__habs2(q), one)) & __hge2_mask(p, __hneg2(one));
    const __half2 masked = halvesOf(bitsOf(q) & keep);
    state[0] = __hmin2(__hadd2(state[0], masked), __hmax2(p, q));
    state[1] = __hfma2(state[2], tiny, masked);
    state[2] = __halves2half2(__high2half(p), __low2half(state[3]));
    state[3] = __floats2half2_rn(__low2float(q) * f[i], __high2float(p) - f[i]);
    walk[(i + r) & 3] = __hfma2(walk[r & 3], tiny, p);
    const __half s = __hfma(__low2half(p), __high2half(q), __hmul(__low2half(masked), __float2half(f[i])));
    const __half t = __hlt(s, __high2half(state[1])) ? __hadd(s, __low2half(one)) : __hsub(s, __float2half(__half2float(s) * 0.5f));
    acc = __hadd2(__hneg2(masked), __half2half2(t));
    h = mixh(mix(mixh(mixh(h, p), q), keep), acc);
    #pragma unroll
    for (int k = 0; k < 4; k++) h = mixh(mixh(h, state[k]), walk[k]);
    h = mixh(h, halvesOf(__shfl_xor_sync(0xffffffffu, bitsOf(state[0]), 1)));
    // what a processor's library and its fused product and sum may round another way: a hash of its own
    g = mixh(g, exp2Halves(__hmin2(__hneg2(__habs2(q)), one)));
    float c[4];
    product(c, bitsOf(p), bitsOf(state[1]), bitsOf(masked));
    g = mixf(mixf(mixf(mixf(g, c[0]), c[1]), c[2]), c[3]);
  }
  out[i] = h;
  fused[i] = g;
}

int main() {
  int n = 0;
  if (cudaGetDeviceCount(&n) != cudaSuccess || n == 0) return 77;
  std::vector<unsigned> a(N), b(N), out(N), fused(N);
  std::vector<float> f(N);
  unsigned s = 12345u;
  auto next = [&] { s = s * 1664525u + 1013904223u; return s >> 8; };
  auto half = [&] {   // the bits of a half: any, a small one, or a special one; a NaN is quiet
    static const unsigned special[] = {0x0000, 0x8000, 0x0001, 0x8001, 0x03ff, 0x0400, 0x7bff, 0xfbff, 0x7c00, 0xfc00, 0x7e00, 0x3c00, 0xbc00};
    const unsigned kind = next() % 8;
    unsigned v = next() & 0xffffu;
    if (kind == 0) v = special[next() % (sizeof special / sizeof *special)];
    else if (kind < 4) v = (v & 0x83ffu) | (next() % 12) << 10;   // below 2^-4: products go under the smallest normal half
    if ((v & 0x7c00u) == 0x7c00u && (v & 0x3ffu)) v |= 0x200u;
    return v;
  };
  for (int i = 0; i < N; i++) {
    a[i] = half() | half() << 16;
    b[i] = half() | half() << 16;
    f[i] = (float)(int)(next() % 2001 - 1000) / 64.0f;
  }
  unsigned *da, *db, *dout, *dfused;
  float *df;
  cudaMalloc(&da, N * 4); cudaMalloc(&db, N * 4); cudaMalloc(&df, N * 4); cudaMalloc(&dout, N * 4); cudaMalloc(&dfused, N * 4);
  cudaMemcpy(da, a.data(), N * 4, cudaMemcpyHostToDevice);
  cudaMemcpy(db, b.data(), N * 4, cudaMemcpyHostToDevice);
  cudaMemcpy(df, f.data(), N * 4, cudaMemcpyHostToDevice);
  halves<<<kBlocks, kThreads>>>(da, db, df, dout, dfused);
  cudaMemcpy(out.data(), dout, N * 4, cudaMemcpyDeviceToHost);
  cudaMemcpy(fused.data(), dfused, N * 4, cudaMemcpyDeviceToHost);
  if (cudaGetLastError() != cudaSuccess) { std::printf("FAIL the kernel did not run\n"); return 1; }
  unsigned h = 2166136261u, g = 2166136261u;
  for (int i = 0; i < N; i++) { h = (h ^ out[i]) * 16777619u; g = (g ^ fused[i]) * 16777619u; }
  std::printf("halves %08x %08x\n", h, g);
  return 0;
}
