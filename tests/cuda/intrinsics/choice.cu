// Choices between two values (a selp, min or max of the emitter's Fn::choice) and shifts that become one instruction (combine in
// check_prove.cpp), against the host. Arms that load, divide or call must stay behind their condition.
#include <cuda_runtime.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>

struct Out { int i[26]; unsigned u[8]; long long l[4]; float f[8]; };

static __host__ __device__ unsigned bits(float f) { unsigned u; memcpy(&u, &f, 4); return u; }

static __host__ __device__ void all(int a, int b, const int *table, float x, float y, Out &o) {
  const unsigned ua = (unsigned)a, ub = (unsigned)b;
  const long long la = (long long)a << 20 | ub >> 12, lb = (long long)b << 20 | ua >> 12;
  int n = 0;
  o.i[n++] = a < b ? a : b;
  o.i[n++] = a < b ? b : a;
  o.i[n++] = a >= b ? a : b;
  o.i[n++] = a <= b ? b : a;
  o.i[n++] = a > -126 ? a : -126;
  o.i[n++] = 7 > a ? a : 7;
  o.i[n++] = a < b ? a : 3;                         // not a min: the arm is another value
  o.i[n++] = ua < ub ? a : b;                       // unsigned compare of the values chosen as int
  o.i[n++] = a == b ? a : b;
  o.i[n++] = a < b ? (int)(ua - 8u) : (int)(ub - 7u);
  o.i[n++] = b != 0 ? (a & 0xffff) / (b | 1) : -1;
  const int *p = (a & 1) ? table : nullptr;
  o.i[n++] = p ? p[b & 15] : -2;                     // the load only where p is not null
  int t = a;
  const int m = t < b ? t : b;                      // t changes after the compare
  t = b - (a & 255);
  o.i[n++] = m;
  o.i[n++] = a < t ? t : a;
  const bool less = t < b;
  t ^= 5;
  o.i[n++] = less ? t : b;                          // t is not the value that was compared
  o.i[n++] = (signed char)ua;
  o.i[n++] = (signed char)(ua >> 8);
  o.i[n++] = (signed char)(ua >> 16);
  o.i[n++] = (signed char)(ua >> 24);
  o.i[n++] = (signed char)(ua >> 11);
  o.i[n++] = (signed char)((ua >> 8 & 0xffffu) >> 4);
  o.i[n++] = (int)((ua >> 8 & 0x7fu) << 24) >> 24;  // 7 bits: no sign
  o.i[n++] = (int)((ua >> 3) << 24) >> 23;          // not a byte
  unsigned w = ua;
  const unsigned high = w >> 8;
  w = ub;                                           // the word changes between the two shifts
  o.i[n++] = (int)(high << 24) >> 24;
  o.i[n++] = (int)w;
  int k = 0;
  o.u[k++] = ua < ub ? ua : ub;
  o.u[k++] = ua < ub ? ub : ua;
  o.u[k++] = (unsigned)(a + 127) << 23;
  o.u[k++] = (127u - ua) << 23;
  o.u[k++] = (ua - 5u) << 31;
  o.u[k++] = (3u - (ua + 9u)) << 16;
  unsigned e = ua + 100u;
  const unsigned e0 = e;
  e = ub;
  o.u[k++] = (e0 << 20) + e;
  o.u[k++] = (ua + ub) << 23;
  o.l[0] = la < lb ? la : lb;
  o.l[1] = la > lb ? la : lb;
  o.l[2] = la < lb ? la + 3 : lb - 3;
  o.l[3] = (la + 5) << 23;
  o.f[0] = x < y ? x : y;                           // with NaNs and zeros of both signs, y is the choice of a compare that fails
  o.f[1] = x > y ? x : y;
  o.f[2] = x < y ? y : x;
  o.f[3] = x < 0.0f ? -x : x;
  o.f[4] = a < b ? x : y;
  o.f[5] = x <= y ? x + 1.0f : y * 2.0f;
  o.f[6] = x == y ? x : 0.0f;
  o.f[7] = a > 0 ? 0.0f : x;
}

__global__ void k(int n, const int *a, const int *b, const int *table, const float *x, const float *y, Out *o) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i < n) all(a[i], b[i], table, x[i], y[i], o[i]);
}

int main() {
  const int e[] = {0, 1, -1, 2, 7, 8, -126, -127, -128, 127, 128, 255, 256, 0x7fff, 0x8000, 0xffff, 0x10000, 0x7fffff7f, -0x7ffff000, 0x12345678, (int)0x87654321, (int)0x80808080, 0x7f7f7f7f};
  const float g[] = {0.0f, -0.0f, 1.0f, -1.0f, NAN, INFINITY, -INFINITY, 1e-40f, 3.5f};
  std::vector<int> a, b;
  std::vector<float> x, y;
  for (int p : e)
    for (int q : e)
      for (int r = 0; r < 4; r++) {
        const size_t s = a.size();
        a.push_back(p); b.push_back(q);
        x.push_back(g[s % 9]); y.push_back(g[s / 9 % 9]);
      }
  const int n = (int)a.size();
  int table[16];
  for (int i = 0; i < 16; i++) table[i] = 1000 + i * i;
  int *da, *db, *dt;
  float *dx, *dy;
  Out *d;
  cudaMalloc(&da, n * 4); cudaMalloc(&db, n * 4); cudaMalloc(&dt, sizeof table); cudaMalloc(&dx, n * 4); cudaMalloc(&dy, n * 4); cudaMalloc(&d, n * sizeof(Out));
  cudaMemcpy(da, a.data(), n * 4, cudaMemcpyHostToDevice);
  cudaMemcpy(db, b.data(), n * 4, cudaMemcpyHostToDevice);
  cudaMemcpy(dt, table, sizeof table, cudaMemcpyHostToDevice);
  cudaMemcpy(dx, x.data(), n * 4, cudaMemcpyHostToDevice);
  cudaMemcpy(dy, y.data(), n * 4, cudaMemcpyHostToDevice);
  k<<<(n + 63) / 64, 64>>>(n, da, db, dt, dx, dy, d);
  std::vector<Out> o(n);
  cudaMemcpy(o.data(), d, n * sizeof(Out), cudaMemcpyDeviceToHost);
  int bad = 0;
  for (int i = 0; i < n; i++) {
    Out w;
    memset(&w, 0, sizeof w);
    all(a[i], b[i], table, x[i], y[i], w);
    for (int j = 0; j < 25; j++) if (w.i[j] != o[i].i[j] && bad++ < 8) printf("i%d(%d, %d): %d, want %d\n", j, a[i], b[i], o[i].i[j], w.i[j]);
    for (int j = 0; j < 8; j++) if (w.u[j] != o[i].u[j] && bad++ < 8) printf("u%d(%d, %d): %x, want %x\n", j, a[i], b[i], o[i].u[j], w.u[j]);
    for (int j = 0; j < 4; j++) if (w.l[j] != o[i].l[j] && bad++ < 8) printf("l%d(%d, %d): %llx, want %llx\n", j, a[i], b[i], o[i].l[j], w.l[j]);
    for (int j = 0; j < 8; j++)
      if (bits(w.f[j]) != bits(o[i].f[j]) && !(w.f[j] != w.f[j] && o[i].f[j] != o[i].f[j]) && bad++ < 8) printf("f%d(%a, %a): %a, want %a\n", j, x[i], y[i], o[i].f[j], w.f[j]);
  }
  printf("choice: %s, %d mismatches\n", cudaGetErrorString(cudaGetLastError()), bad);
  return bad != 0;
}
