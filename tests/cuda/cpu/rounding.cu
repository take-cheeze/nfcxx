// Rounding on a processor (NFCXX_CUDA_TARGET=cpu and hexagon, docs/notes/cuda-cpu.md): floorf, ceilf and truncf, a fused product
// and sum rounded down (__fmaf_rd) and cuda_fp8.h's e4m3 pairs as halves, each against the host's: the library's functions, its
// fmaf in the mode that rounds down, and the format's definition. The processor's versions do without the library and, in the
// usual range, without doubles. Prints the count of values that differ.
#include <cuda_runtime.h>
#include <cuda_fp16.h>
#include <cuda_fp8.h>
#include <cfenv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

constexpr int kThreads = 256, kBlocks = 256, N = kBlocks * kThreads;

__global__ void rounding(const float *a, const float *b, const float *c, float *out) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  out[4 * i] = floorf(a[i]);
  out[4 * i + 1] = ceilf(a[i]);
  out[4 * i + 2] = truncf(a[i]);
  out[4 * i + 3] = __fmaf_rd(a[i], b[i], c[i]);
}
__global__ void e4m3(float *out) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  const float2 v = __half22float2(__half2(__nv_cvt_fp8x2_to_halfraw2((__nv_fp8x2_storage_t)i, __NV_E4M3)));
  out[2 * i] = v.x;
  out[2 * i + 1] = v.y;
}

static unsigned bits(float x) { unsigned u; std::memcpy(&u, &x, 4); return u; }
static float flt(unsigned u) { float x; std::memcpy(&x, &u, 4); return x; }
static bool same(float x, float y) { return bits(x) == bits(y) || (x != x && y != y); }
static unsigned long long seed = 0x9e3779b97f4a7c15ull;
static unsigned rnd() { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return (unsigned)(seed >> 16); }
static float e4m3_value(unsigned x) {
  const unsigned e = x >> 3 & 15u, m = x & 7u;
  if ((x & 0x7fu) == 0x7fu) return flt(0x7fc00000u);
  const float v = e ? std::ldexp(1.0f + (float)m / 8.0f, (int)e - 7) : (float)m / 512.0f;
  return x & 0x80u ? -v : v;
}

int main() {
  std::vector<float> a(N), b(N), c(N), want(4 * N), out(4 * N), pairs(2 * N);
  for (int i = 0; i < N; i++) {
    const unsigned k = rnd() & 7u;
    a[i] = flt(rnd()); b[i] = flt(rnd()); c[i] = flt(rnd());
    if (k < 5) {   // near each other, where a sum cancels or rounds at a tie; small values for the functions of an integer
      a[i] = flt((rnd() & 0x807fffffu) | (110u + (rnd() & 31u)) << 23);
      b[i] = flt((rnd() & 0x807fffffu) | (110u + (rnd() & 31u)) << 23);
      const float p = a[i] * b[i];
      c[i] = flt((rnd() & 0x807fffffu) | (bits(p) & 0x7f800000u));
      if (k == 1) c[i] = -p;
      if (k == 2) c[i] = flt(bits(-p) + (rnd() & 3u) - 1u);
      if (k == 3) b[i] = flt((bits(b[i]) & 0x80000000u) | (110u + (rnd() & 31u)) << 23);
      if (k == 4) { a[i] = (float)(int)(rnd() & 0xffffu) * 0.25f - 4096.0f; b[i] = (float)(rnd() & 0xffu); c[i] = (float)(rnd() & 0xffffffu) / 16777216.0f; }
    } else if (k == 5) {
      if (rnd() & 1u) a[i] = rnd() & 1u ? 0.0f : -0.0f; else c[i] = 0.0f;
    }
  }
  for (int i = 0; i < N; i++) { want[4 * i] = std::floor(a[i]); want[4 * i + 1] = std::ceil(a[i]); want[4 * i + 2] = std::trunc(a[i]); }
  std::fesetround(FE_DOWNWARD);
  for (int i = 0; i < N; i++) { volatile float x = a[i], y = b[i], z = c[i]; volatile float r = std::fmaf(x, y, z); want[4 * i + 3] = r; }
  std::fesetround(FE_TONEAREST);
  float *da, *db, *dc, *d;
  cudaMalloc(&da, N * 4); cudaMalloc(&db, N * 4); cudaMalloc(&dc, N * 4); cudaMalloc(&d, 4 * N * 4);
  cudaMemcpy(da, a.data(), N * 4, cudaMemcpyHostToDevice); cudaMemcpy(db, b.data(), N * 4, cudaMemcpyHostToDevice);
  cudaMemcpy(dc, c.data(), N * 4, cudaMemcpyHostToDevice);
  rounding<<<kBlocks, kThreads>>>(da, db, dc, d);
  cudaMemcpy(out.data(), d, 4 * N * 4, cudaMemcpyDeviceToHost);
  e4m3<<<kBlocks, kThreads>>>(d);
  cudaMemcpy(pairs.data(), d, 2 * N * 4, cudaMemcpyDeviceToHost);
  if (cudaGetLastError() != cudaSuccess) { std::printf("FAIL a kernel did not run\n"); return 1; }
  int bad = 0;
  static const char *const names[] = {"floorf", "ceilf", "truncf", "__fmaf_rd"};
  for (int i = 0; i < 4 * N; i++)
    if (!same(out[i], want[i]) && bad++ < 8)
      std::printf("%s(%a, %a, %a): %a, not %a\n", names[i & 3], (double)a[i / 4], (double)b[i / 4], (double)c[i / 4], (double)out[i], (double)want[i]);
  for (int i = 0; i < 2 * N; i++) {
    const float w = e4m3_value((unsigned)(i / 2) >> (8 * (i & 1)) & 0xffu);
    if (!same(pairs[i], w) && bad++ < 8) std::printf("e4m3 pair %04x, half %d: %a, not %a\n", i / 2, i & 1, (double)pairs[i], (double)w);
  }
  std::printf("rounding: %d of %d values differ\n", bad, 6 * N);
  return bad != 0;
}
