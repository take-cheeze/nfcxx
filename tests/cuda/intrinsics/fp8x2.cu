// cuda_fp8.h's pair conversions: __nv_cvt_fp8x2_to_halfraw2 over all 65536 pairs (e4m3 and e5m2), and __nv_cvt_float2_to_fp8x2 (e4m3,
// saturating) over the floats around each rounding boundary and over 2^20 bit patterns. From sm_89 on they are the hardware's
// instructions, below it integer code: run.sh runs both against this file's own reference.
#include <cuda_runtime.h>
#include <cuda_fp8.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>

__global__ void unpack(int n, unsigned *e4, unsigned *e5) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  const __half2_raw a = __nv_cvt_fp8x2_to_halfraw2((__nv_fp8x2_storage_t)i, __NV_E4M3);
  const __half2_raw b = __nv_cvt_fp8x2_to_halfraw2((__nv_fp8x2_storage_t)i, __NV_E5M2);
  e4[i] = a.x | (unsigned)a.y << 16;
  e5[i] = b.x | (unsigned)b.y << 16;
}

__global__ void pack(int n, const float *x, unsigned short *r) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i < n) r[i] = __nv_cvt_float2_to_fp8x2(make_float2(x[2 * i], x[2 * i + 1]), __NV_SATFINITE, __NV_E4M3);
}

// the value of 1 sign, E exponent and M mantissa bits
static double value(unsigned b, int E, int M) {
  const int e = b >> M & ((1 << E) - 1), m = b & ((1 << M) - 1), bias = (1 << (E - 1)) - 1;
  const double v = e ? ldexp(1.0 + ldexp((double)m, -M), e - bias) : ldexp((double)m, 1 - bias - M);
  return b >> (E + M) & 1 ? -v : v;
}
static bool half_is(unsigned h, unsigned b, int E, int M) {
  const unsigned mag = b & 0x7f;
  if (E == 4 ? mag == 0x7f : mag > 0x7c) return (h & 0x7fff) > 0x7c00;           // a NaN
  if (E == 5 && mag == 0x7c) return h == ((b & 0x80) << 8 | 0x7c00);           // an infinity
  return value(h, 5, 10) == value(b, E, M) && (h >> 15) == (b >> 7);
}
// the nearest e4m3 value (the even one of two), at most 448
static unsigned e4m3(float f) {
  unsigned u;
  memcpy(&u, &f, 4);
  const unsigned s = u >> 24 & 0x80;
  if (f != f) return 0x7f;
  unsigned best = 0;
  double d = INFINITY;
  for (unsigned b = 0; b < 0x7f; b++) {
    const double t = fabs(value(b, 4, 3) - fabs((double)f));
    if (t < d || (t == d && !(b & 1))) best = b, d = t;
  }
  return isinf(f) || fabsf(f) >= 448.0f ? s | 0x7e : s | best;
}

int main() {
  const int n = 65536;
  std::vector<unsigned> a(n), b(n);
  unsigned *da, *db;
  cudaMalloc(&da, n * 4); cudaMalloc(&db, n * 4);
  unpack<<<n / 256, 256>>>(n, da, db);
  cudaMemcpy(a.data(), da, n * 4, cudaMemcpyDeviceToHost);
  cudaMemcpy(b.data(), db, n * 4, cudaMemcpyDeviceToHost);
  int bad = 0;
  for (unsigned i = 0; i < (unsigned)n; i++)
    bad += !(half_is(a[i] & 0xffff, i & 0xff, 4, 3) && half_is(a[i] >> 16, i >> 8, 4, 3) && half_is(b[i] & 0xffff, i & 0xff, 5, 2) && half_is(b[i] >> 16, i >> 8, 5, 2));
  const int unpacked = bad;
  std::vector<float> x;
  for (int s = 0; s < 2; s++)
    for (unsigned k = 0; k < 0x7f; k++) {
      const float v = (float)value(k, 4, 3), w = (float)value(k + 1, 4, 3), mid = (v + w) / 2;
      for (float f : {v, mid, nextafterf(mid, 0.0f), nextafterf(mid, 1e9f), nextafterf(v, 1e9f)}) x.push_back(s ? -f : f);
    }
  for (float f : {INFINITY, -INFINITY, NAN, 1e30f, -1e30f, 1e-30f, -1e-30f, 1e-42f}) x.push_back(f);
  for (unsigned k = 0; k < 1u << 20; k++) {   // exponents from 2^-14 to 2^13, every sign and 15 bits of mantissa
    const unsigned u = (k & 1) << 31 | (113 + (k >> 1) % 28) << 23 | (k * 2654435761u >> 9);
    float f;
    memcpy(&f, &u, 4);
    x.push_back(f);
  }
  const int m = (int)x.size() / 2;
  std::vector<unsigned short> r(m);
  float *dx;
  unsigned short *dr;
  cudaMalloc(&dx, x.size() * 4); cudaMalloc(&dr, m * 2);
  cudaMemcpy(dx, x.data(), x.size() * 4, cudaMemcpyHostToDevice);
  pack<<<(m + 255) / 256, 256>>>(m, dx, dr);
  cudaMemcpy(r.data(), dr, m * 2, cudaMemcpyDeviceToHost);
  for (int i = 0; i < m; i++) {
    const unsigned lo = e4m3(x[2 * i]), hi = e4m3(x[2 * i + 1]);
    const bool ok = ((r[i] & 0xff) == lo || (lo == 0x7f && (r[i] & 0x7f) == 0x7f)) && ((r[i] >> 8) == hi || (hi == 0x7f && (r[i] >> 8 & 0x7f) == 0x7f));
    if (!ok && bad++ < 4) printf("%a %a: %04x, want %02x%02x\n", x[2 * i], x[2 * i + 1], r[i], hi, lo);
  }
  printf("fp8x2: %s, %d pairs unpacked and %d packed wrong\n", cudaGetErrorString(cudaGetLastError()), unpacked, bad - unpacked);
  return bad != 0;
}
