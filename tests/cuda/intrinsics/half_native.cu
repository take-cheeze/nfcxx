// The half operations as native f16 instructions (compares, + - *, min and max, the lanes of a half2) against the same
// operation in float rounded to half once, which is what cuda_fp16.h defines: every one of the 65536 halves with a set of
// second operands (zeros, subnormals, the limits, infinities, NaNs, ties). The results must be the same bits, except that a
// NaN may be any NaN.
#include <cuda_runtime.h>
#include <cuda_fp16.h>
#include <stdio.h>

#define SECONDS 48
#define OPS 16

__device__ __forceinline__ unsigned bits(__half h) { return __half_as_ushort(h); }
__device__ __forceinline__ bool same(unsigned a, unsigned b) {
  const bool na = (a & 0x7fff) > 0x7c00, nb = (b & 0x7fff) > 0x7c00;
  return na || nb ? na && nb : a == b;
}
__device__ __forceinline__ unsigned rounded(float f) { return bits(__float2half(f)); }

__global__ void check(unsigned *bad, unsigned *first, const unsigned short *second) {
  const unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
  const __half a = __ushort_as_half((unsigned short)i);
  const float fa = __half2float(a);
  for (int j = 0; j < SECONDS; j++) {
    const __half b = __ushort_as_half(second[j]);
    const float fb = __half2float(b);
    const bool nan_a = fa != fa, nan_b = fb != fb;
    bool ok[OPS];
    ok[0] = (__hgt(a, b) != 0) == (fa > fb);
    ok[1] = (__hlt(a, b) != 0) == (fa < fb);
    ok[2] = (__hge(a, b) != 0) == (fa >= fb);
    ok[3] = (__hle(a, b) != 0) == (fa <= fb);
    ok[4] = (__heq(a, b) != 0) == (fa == fb);
    ok[5] = (__hne(a, b) != 0) == (fa != fb && !nan_a && !nan_b);
    ok[6] = same(bits(__hadd(a, b)), rounded(fa + fb));
    ok[7] = same(bits(__hsub(a, b)), rounded(fa - fb));
    ok[8] = same(bits(__hmul(a, b)), rounded(fa * fb));
    ok[9] = same(bits(a + b), rounded(fa + fb)) && same(bits(a - b), rounded(fa - fb)) && same(bits(a * b), rounded(fa * fb));
    // the greater and the lesser, the other one for a NaN, and +0 above -0
    const unsigned hi = nan_a ? bits(b) : nan_b ? bits(a) : fa > fb ? bits(a) : fb > fa ? bits(b) : bits(a) & bits(b);
    const unsigned lo = nan_a ? bits(b) : nan_b ? bits(a) : fa < fb ? bits(a) : fb < fa ? bits(b) : bits(a) | bits(b);
    ok[10] = same(bits(__hmax(a, b)), hi);
    ok[11] = same(bits(__hmin(a, b)), lo);
    const __half2 p = __halves2half2(a, b);
    ok[12] = bits(__low2half(p)) == bits(a) && bits(__high2half(p)) == bits(b);
    const __half2 n = __hneg2(p), m = __habs2(p);
    ok[13] = same(bits(__low2half(n)), bits(a) ^ 0x8000u) && same(bits(__high2half(n)), bits(b) ^ 0x8000u);
    ok[14] = same(bits(__low2half(m)), bits(a) & 0x7fffu) && same(bits(__high2half(m)), bits(b) & 0x7fffu);
    const __half2 q = __halves2half2(__high2half(p), __low2half(p));   // the halves swapped
    ok[15] = bits(__low2half(q)) == bits(b) && bits(__high2half(q)) == bits(a);
    for (int k = 0; k < OPS; k++)
      if (!ok[k] && atomicAdd(&bad[k], 1u) == 0) first[k] = i << 16 | bits(b);
  }
}

// The state of a blend loop: a half2 whose high lane is read and whose low lane is replaced, across branches.
struct Blend {
  __half2 rg, bt;
  int last;
  __device__ __half T() const { return __high2half(bt); }
};

__global__ void blend(float *out, const unsigned short *second) {
  const unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
  Blend px{};
  px.bt = __halves2half2(__float2half(0.0f), __float2half(128.0f));
  __half low = __float2half(0.0f), T = __float2half(128.0f);
  bool ok = true;
  for (int j = 0; j < 40; j++) {
    const __half alpha = __float2half((float)((i * 7 + j * 13) % 64) / 64.0f);
    if (__hlt(alpha, __float2half(0.125f))) continue;
    if (!__hgt(px.T(), __float2half(0.5f))) break;
    const __half w = __hmul(px.T(), alpha);
    px.bt = __hfma2(__halves2half2(w, w), __halves2half2(__float2half(0.5f), __float2half(-1.0f)), px.bt);
    low = __hfma(w, __float2half(0.5f), low);
    T = __hfma(w, __float2half(-1.0f), T);
    if (j % 8 == 7) {
      px.bt = __halves2half2(__float2half(0.0f), px.T());
      low = __float2half(0.0f);
    }
    px.last = j;
    ok = ok && bits(px.T()) == bits(T) && bits(__low2half(px.bt)) == bits(low);
  }
  out[i] = ok ? (float)px.last : -1.0f;
}

int main() {
  const unsigned short second[SECONDS] = {
      0x0000, 0x8000, 0x0001, 0x8001, 0x0002, 0x01ff, 0x0200, 0x83ff, 0x03ff, 0x0400, 0x8400, 0x0401,
      0x07ff, 0x0800, 0x1000, 0x1400, 0x9400, 0x1800, 0x2e66, 0x3555, 0x37ff, 0x3800, 0xb800, 0x3801,
      0x3bff, 0x3c00, 0xbc00, 0x3c01, 0xbc01, 0x3e00, 0x4000, 0xc000, 0x4248, 0x4900, 0x5640, 0x63ff,
      0x6400, 0x6800, 0xe801, 0x7800, 0x7bff, 0xfbff, 0x7bfe, 0x7c00, 0xfc00, 0x7e00, 0xfe00, 0x7c01};
  unsigned *bad, *first;
  unsigned short *dsecond;
  float *out;
  unsigned hbad[OPS], hfirst[OPS];
  static float hout[4096];
  cudaMalloc((void **)&bad, sizeof hbad);
  cudaMalloc((void **)&first, sizeof hfirst);
  cudaMalloc((void **)&dsecond, sizeof second);
  cudaMalloc((void **)&out, sizeof hout);
  cudaMemset(bad, 0, sizeof hbad);
  cudaMemset(first, 0, sizeof hfirst);
  cudaMemcpy(dsecond, second, sizeof second, cudaMemcpyHostToDevice);
  check<<<256, 256>>>(bad, first, dsecond);
  blend<<<16, 256>>>(out, dsecond);
  cudaError_t err = cudaDeviceSynchronize();
  cudaMemcpy(hbad, bad, sizeof hbad, cudaMemcpyDeviceToHost);
  cudaMemcpy(hfirst, first, sizeof hfirst, cudaMemcpyDeviceToHost);
  cudaMemcpy(hout, out, sizeof hout, cudaMemcpyDeviceToHost);
  unsigned total = 0;
  for (int k = 0; k < OPS; k++) {
    if (hbad[k]) printf("operation %d: %u mismatches, first %04x with %04x\n", k, hbad[k], hfirst[k] >> 16, hfirst[k] & 0xffff);
    total += hbad[k];
  }
  int last = 0;
  for (int i = 0; i < 4096; i++) {
    if (hout[i] < 0) total++;
    if (hout[i] > last) last = (int)hout[i];
  }
  if (last < 8) total++;   // the loop ran for a while
  printf("half native: %s, %u mismatches\n", err ? cudaGetErrorString(err) : "no error", total);
  return total != 0 || err != cudaSuccess;
}
