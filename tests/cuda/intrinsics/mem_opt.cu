// The last passes of the PTX emitter (tools/pathb-ptx-emit/mem_opt.cpp): float4 and float2 members in one access, loads of __constant__ data
// from the constant bank, atomics without a used result as reductions, and 64-bit arithmetic cut to an int in 32 bits. The host computes
// the same; several kernels have what such a pass may get wrong: accesses that overlap or alias, a member read between two writes, values
// past 32 bits, and an atomic whose result is used after all.
#include <math.h>
#include <cuda_runtime.h>
#include <stdio.h>
#include <string.h>

#define N 64
struct Rec { float4 a, b; };
struct Mixed { float2 p; int i; float f; };

__constant__ int c_scale[4];
__constant__ const float *c_ptr;
__constant__ float4 c_vec[3];

__global__ void vecs(Rec *__restrict__ r, const float4 *in, float *out, float2 *pairs) {
  const int i = threadIdx.x;
  const float4 v = in[i];
  r[i].a = make_float4(v.x + 1, v.y, v.z, v.w);
  r[i].b = make_float4(0.f, 0.f, 0.f, 0.f);
  out[i] = in[N - 1 - i].x + in[N - 1 - i].y + in[N - 1 - i].z;  // three of four members
  pairs[i] = make_float2(v.w, v.x);
}

// the second write's members come from what the first wrote, through another pointer to the same memory
__global__ void alias(float4 *p, float *q) {
  const int i = threadIdx.x;
  p[i].x = 1.f + i;
  p[i].y = q[4 * i] * 2.f;
  p[i].z = q[4 * i + 1] * 2.f;
  p[i].w = q[4 * i + 2] * 2.f;
  p[i].x = q[4 * i + 3] + 5.f;
}

__global__ void mixed(Mixed *m, int *out) {
  const int i = threadIdx.x;
  const int before = m[i].i;
  m[i].i = before + 1;
  m[i].f = (float)before;
  out[i] = before + m[i].i;
  m[i].p.x = m[i].f;
  m[i].p.y = 3.f;
}

__global__ void consts(int *o, float *f) {
  const int i = threadIdx.x;
  o[i] = c_scale[0] + c_scale[i & 3] * 10;
  f[i] = c_ptr[i] + c_vec[i % 3].y + c_vec[2].w;
}

__global__ void atoms(int *sum, unsigned *bits, int *slot, unsigned long long *wide, float *fsum) {
  const int i = threadIdx.x;
  atomicAdd(sum, i);
  atomicOr(bits, 1u << (i & 31));
  atomicMax(sum + 1, i * 3);
  atomicAdd(wide, 0x100000000ull + i);
  atomicAdd(fsum, 1.0f);
  const int k = atomicAdd(sum + 2, 1);  // used
  slot[k] = 1;
  int unused = atomicAdd(sum + 3, 2);
  if (i < 0) slot[0] = unused;  // the front end does not know that this never runs
}

__global__ void narrow(int *o, long long *w, const long long *in) {
  const int i = threadIdx.x;
  const long long a = in[i];
  const long long s = a * 7 + (long long)i * a - 5;
  o[4 * i] = (int)s;
  o[4 * i + 1] = (int)(unsigned long long)((s ^ 0x7fffffffffll) + (a & ~(long long)i));
  o[4 * i + 2] = (int)(s >> 3);        // needs the high half
  o[4 * i + 3] = (int)((a + i) / 3);   // so does this
  w[3 * i] = (long long)(int)a * i;    // a widening product
  w[3 * i + 1] = a * 16;
  w[3 * i + 2] = (long long)(unsigned)a * (unsigned)(i + 0x7fffffff);
}

// signed bytes and shorts of words to float: only a byte is converted as one, and a word that changes is not read late
__global__ void bytes(float *o, const unsigned *in, const short *hs) {
  const int i = threadIdx.x;
  unsigned x = in[i];
  const int b0 = (signed char)x, b1 = (signed char)(x >> 8), b2 = (signed char)(x >> 16), b3 = (signed char)(x >> 24);
  const int u1 = (unsigned char)(x >> 8), s0 = (short)x, h1 = (signed char)((unsigned short)hs[i] >> 8);
  const int odd = (int)(x << 20) >> 24;
  x = x * 3 + 1;
  o[8 * i] = b0;
  o[8 * i + 1] = b1;
  o[8 * i + 2] = b2;
  o[8 * i + 3] = b3;
  o[8 * i + 4] = u1;
  o[8 * i + 5] = s0 + (signed char)(x >> 8);
  o[8 * i + 6] = h1;
  o[8 * i + 7] = odd;
}

// min and max of floats are fminf and fmaxf (a NaN loses); a division by a power of two is exact as a product
__global__ void floats(float *o, const float *x, const float *y) {
  const int i = threadIdx.x;
  const float a = x[i], b = y[i];
  o[8 * i] = min(a, b);
  o[8 * i + 1] = max(a, b);
  o[8 * i + 2] = a / 16;
  o[8 * i + 3] = a / 0.125f;
  o[8 * i + 4] = a / -8.0f;
  o[8 * i + 5] = a / 3.0f;
  o[8 * i + 6] = a / 1.7014118346046923e38f;
  o[8 * i + 7] = a / 1.1754943508222875e-38f;
}

// an index that a loop changes after a copy of it was taken: in[k] and in[j] are different elements, not one vector
__global__ void moving(float4 *o, const float4 *in, int steps) {
  int j = threadIdx.x;
  const int k = j;
  for (int a = 0; a < steps; a++) j += a;
  const float x = in[k].x, y = in[k].y, z = in[j].z, w = in[j].w;
  o[k].x = x;
  o[k].y = y;
  o[j].z = z;
  o[j].w = w;
}

template <class T> T *dev(int n) { T *p; cudaMallocManaged((void **)&p, n * sizeof(T)); memset((void *)p, 0, n * sizeof(T)); return p; }

int main() {
  int bad = 0;
  Rec *r = dev<Rec>(N);
  float4 *in = dev<float4>(N), *al = dev<float4>(N);
  float *out = dev<float>(N), *f = dev<float>(N), *tab = dev<float>(N), *fsum = dev<float>(1);
  float2 *pr = dev<float2>(N);
  Mixed *m = dev<Mixed>(N);
  int *mo = dev<int>(N), *o = dev<int>(N), *sum = dev<int>(4), *slot = dev<int>(N), *no = dev<int>(4 * N);
  unsigned *bits = dev<unsigned>(1);
  unsigned long long *wide = dev<unsigned long long>(1);
  long long *w = dev<long long>(3 * N), *a = dev<long long>(N);
  for (int i = 0; i < N; i++) {
    in[i] = make_float4(i, 2 * i, 3 * i, 4 * i + 1); al[i] = make_float4(0, 0, 0, 100 + i); m[i].i = 7 * i; tab[i] = 0.5f * i;
    a[i] = (i & 1 ? -1 : 1) * (0x123456789all * (i + 1) + (1ll << (i % 40)));
  }
  const int scale[4] = {3, 5, 7, 11};
  const float4 vec[3] = {{1, 2, 3, 4}, {5, 6, 7, 8}, {9, 10, 11, 12}};
  const float *tp = tab;
  cudaMemcpyToSymbol(c_scale, scale, sizeof scale);
  cudaMemcpyToSymbol(c_ptr, &tp, sizeof tp);
  cudaMemcpyToSymbol(c_vec, vec, sizeof vec);
  vecs<<<1, N>>>(r, in, out, pr);
  alias<<<1, N>>>(al, (float *)al);
  mixed<<<1, N>>>(m, mo);
  consts<<<1, N>>>(o, f);
  atoms<<<1, N>>>(sum, bits, slot, wide, fsum);
  narrow<<<1, N>>>(no, w, a);
  float *bo = dev<float>(8 * N);
  unsigned *words = dev<unsigned>(N);
  short *hs = dev<short>(N);
  for (int i = 0; i < N; i++) { words[i] = 0x9e3779b9u * (i + 1); hs[i] = (short)(i * 1031 - 32768); }
  bytes<<<1, N>>>(bo, words, hs);
  float *fo = dev<float>(8 * N), *fx = dev<float>(N), *fy = dev<float>(N);
  const float special[8] = {NAN, INFINITY, -INFINITY, 0.0f, 1.0e-45f, -3.0e-39f, 3.4028235e38f, 1.1754944e-38f};
  for (int i = 0; i < N; i++) {
    fx[i] = i % 3 ? 1.7f * i - 20 : special[i / 3 % 8];
    fy[i] = i % 5 ? 3.0f * i - 60 : NAN;
  }
  floats<<<1, N>>>(fo, fx, fy);
  float4 *mvo = dev<float4>(64), *mvi = dev<float4>(64);  // 0 + 1 + ... + 7 = 28 elements further
  for (int i = 0; i < 64; i++) { mvi[i] = make_float4(i, i + 0.25f, i + 0.5f, i + 0.75f); mvo[i] = make_float4(-1, -1, -1, -1); }
  moving<<<1, 32>>>(mvo, mvi, 8);
  const cudaError_t e = cudaDeviceSynchronize();
  for (int i = 0; i < 64; i++) {
    const bool lo = i < 32, hi = i >= 28 && i < 60;
    bad += mvo[i].x != (lo ? mvi[i].x : -1) || mvo[i].y != (lo ? mvi[i].y : -1) || mvo[i].z != (hi ? mvi[i].z : -1) || mvo[i].w != (hi ? mvi[i].w : -1);
  }
  for (int i = 0; i < N; i++) {
    const int j = N - 1 - i;
    bad += !(r[i].a.x == i + 1 && r[i].a.y == 2 * i && r[i].a.z == 3 * i && r[i].a.w == 4 * i + 1);
    bad += !(r[i].b.x == 0 && r[i].b.y == 0 && r[i].b.z == 0 && r[i].b.w == 0) + (out[i] != 6 * j);
    bad += !(pr[i].x == 4 * i + 1 && pr[i].y == i);
    const float x = 1.f + i, y = 2 * x, z = 2 * y, q = 2 * z;
    bad += !(al[i].x == q + 5 && al[i].y == y && al[i].z == z && al[i].w == q);
    bad += !(m[i].i == 7 * i + 1 && m[i].f == 7 * i && m[i].p.x == 7 * i && m[i].p.y == 3 && mo[i] == 14 * i + 1);
    bad += (o[i] != 3 + 10 * scale[i & 3]) + (f[i] != 0.5f * i + vec[i % 3].y + 12) + (slot[i] != 1);
    volatile float a_ = fx[i], b_ = fy[i], d3 = 3.0f, big = 1.7014118346046923e38f, tiny = 1.1754943508222875e-38f;
    const float fw[8] = {fminf(a_, b_), fmaxf(a_, b_), a_ / 16, a_ / 0.125f, a_ / -8.0f, a_ / d3, a_ / big, a_ / tiny};
    for (int k = 0; k < 8; k++) bad += !(fo[8 * i + k] == fw[k] || (fo[8 * i + k] != fo[8 * i + k] && fw[k] != fw[k]));
    const unsigned u = words[i], u3 = u * 3 + 1;
    const float want[8] = {(float)(signed char)u, (float)(signed char)(u >> 8), (float)(signed char)(u >> 16), (float)(signed char)(u >> 24),
                           (float)(unsigned char)(u >> 8), (float)((short)u + (signed char)(u3 >> 8)),
                           (float)(signed char)((unsigned short)hs[i] >> 8), (float)((int)(u << 20) >> 24)};
    for (int k = 0; k < 8; k++) bad += bo[8 * i + k] != want[k];
    const long long s = a[i] * 7 + (long long)i * a[i] - 5;
    bad += (no[4 * i] != (int)s) + (no[4 * i + 1] != (int)((s ^ 0x7fffffffffll) + (a[i] & ~(long long)i)));
    bad += (no[4 * i + 2] != (int)(s >> 3)) + (no[4 * i + 3] != (int)((a[i] + i) / 3));
    bad += (w[3 * i] != (long long)(int)a[i] * i) + (w[3 * i + 1] != a[i] * 16);
    bad += w[3 * i + 2] != (long long)(unsigned)a[i] * (unsigned)(i + 0x7fffffff);
  }
  bad += (sum[0] != N * (N - 1) / 2) + (sum[1] != 3 * (N - 1)) + (sum[2] != N) + (sum[3] != 2 * N) + (*bits != ~0u) + (*fsum != N);
  bad += *wide != 0x100000000ull * N + N * (N - 1) / 2;
  printf("mem opt: %s, %d wrong\n", e == cudaSuccess ? "no error" : cudaGetErrorString(e), bad);
  return bad != 0;
}
