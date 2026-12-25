// References to a struct's members that are chosen by a switch, a branch or a loop: the struct may live in registers
// only where the member is known at each use. Each case runs on the device and on the host, with the same code.
#include <cuda_runtime.h>
#include <cstdio>
#include <cstring>

struct V3 {
  float x, y, z;
  __host__ __device__ __forceinline__ V3(float a, float b, float c) : x(a), y(b), z(c) {}
  __host__ __device__ __forceinline__ const float &operator[](const int i) const {
    switch (i) {
    default:
    case 0: return x;
    case 1: return y;
    case 2: return z;
    }
  }
  __host__ __device__ __forceinline__ float &operator[](const int i) {
    switch (i) {
    case 0: return x;
    case 1: return y;
    default: return z;
    }
  }
  __host__ __device__ __forceinline__ const float &by_if(int i) const {
    if (i == 0) return x;
    if (i == 1) return y;
    return z;
  }
};
struct M3 {
  V3 c[3];
  __host__ __device__ __forceinline__ M3(const float *p) : c{V3(p[0], p[1], p[2]), V3(p[3], p[4], p[5]), V3(p[6], p[7], p[8])} {}
  __host__ __device__ __forceinline__ const V3 &operator[](int i) const { return c[i]; }
  __host__ __device__ __forceinline__ V3 &operator[](int i) { return c[i]; }
};
__host__ __device__ __forceinline__ int through(int i) {  // arms that fall into the next one, a break, an arm with a branch
  int r = 0;
  switch (i) {
  case 3: r += 100;
  case 1: r += 10; break;
  case 7: if (r == 0) break; r += 5; break;
  case 2: r += 1;
  default: r += 1000;
  }
  return r;
}
__host__ __device__ __forceinline__ unsigned wide(unsigned i) { switch (i) { case 0xffffffffu: return 5; case 1u: return 6; default: return 7; } }
constexpr int N = 64;
#define PUT(v) do { out[n++] = (float)(v); } while (0)

__host__ __device__ __forceinline__ int constant_index(const float *p, int, float *out) {
  int n = 0;
  const V3 a(p[0], p[1], p[2]);
  PUT(a[0]); PUT(a[1]); PUT(a[2]); PUT(a[5]); PUT(a[-1]);
  PUT(a.by_if(0)); PUT(a.by_if(1)); PUT(a.by_if(2));
  const M3 m(p);
#pragma unroll
  for (int i = 0; i < 3; ++i)
#pragma unroll
    for (int j = 0; j < 3; ++j) { PUT(m[i][j]); PUT(m[j][i] - a[j]); PUT(m[i].by_if(j)); }
  PUT(through(1)); PUT(through(2)); PUT(through(3)); PUT(through(7)); PUT(through(9));
  PUT(wide(0xffffffffu)); PUT(wide(1)); PUT(wide(2));
  return n;
}
__host__ __device__ __forceinline__ int runtime_index(const float *p, int t, float *out) {
  int n = 0;
  const V3 a(p[0], p[1], p[2]);
  const M3 m(p);
  PUT(a[t % 3]); PUT(a[t % 5]); PUT(a.by_if(t % 3)); PUT(m[t % 3][(t / 3) % 3]); PUT(m[1][t % 3]); PUT(m[t % 3][2]);
  PUT(through(t % 11)); PUT(wide(t % 3 - 1));
  return n;
}
__host__ __device__ __forceinline__ int writes(const float *p, int t, float *out) {
  int n = 0;
  V3 a(p[0], p[1], p[2]);
  a[0] = 10 + p[3]; a[2] += 1; a[1] *= a[0];
  PUT(a.x); PUT(a.y); PUT(a.z);
  M3 m(p);
#pragma unroll
  for (int i = 0; i < 3; ++i) m[i][2 - i] = a[i] + m[2 - i][i];
#pragma unroll
  for (int i = 0; i < 9; ++i) PUT(m[i / 3][i % 3]);
  V3 b(p[3], p[4], p[5]);
  b[t % 3] = -1;
  PUT(b.x); PUT(b.y); PUT(b.z);
  return n;
}
__host__ __device__ __forceinline__ int branches(const float *p, int t, float *out) {
  int n = 0;
  V3 a(p[0], p[1], p[2]), b(p[3], p[4], p[5]);
  const float *q = &a.x;
  if (t & 1) q = &a.y;
  PUT(*q);
  const float *r;
  if (t & 2) r = &a.z; else r = &a.x;
  PUT(*r);
  const float *s;                      // the same member on both paths
  if (t & 4) { s = &b.y; PUT(1); } else { PUT(2); s = &b.y; }
  PUT(*s);
  const float &u = (t & 1) ? a.x : b.z;
  PUT(u);
  float *w = t & 8 ? &b.x : &b.z;
  *w = 77;
  PUT(b.x); PUT(b.y); PUT(b.z);
  const float *e = p;                  // an address outside the struct on one path
  if (t & 1) e = &a.y;
  PUT(*e);
  return n;
}
__host__ __device__ __forceinline__ int loops(const float *p, int t, float *out) {
  int n = 0;
  const V3 a(p[0], p[1], p[2]);
  const float *q = &a.x;               // carried around a loop: read before the store that changes it
  float sum = 0;
  for (int i = 0; i < 2 + t % 4; ++i) { sum = sum * 3 + *q; q = (i & 1) ? &a.y : &a.z; }
  PUT(sum); PUT(*q);
  const float *s = p + 4;
  for (int i = 0; i < 1 + t % 3; ++i) { sum += *s; s = &a.y; }
  PUT(sum);
  int k = 0;                           // a loop that ends in its first turn, and one that may not
  for (;;) { k += 1; if (k > 0) break; k = 50; }
  PUT(k);
  for (;;) { k += t % 5; switch (k % 2) { case 0: k += 3; break; default: k += 2; } if (k > 9) break; k += 1; }
  PUT(k);
#pragma unroll
  for (int c = 0; c < 3; ++c) { for (;;) { if (a[c] > 2) { sum += a[c]; break; } sum -= 1; break; } PUT(sum); }
  return n;
}

#define THREAD (blockIdx.x * blockDim.x + threadIdx.x)
__global__ void k_constant_index(const float *p, float *out) { constant_index(p, THREAD, out + THREAD * N); }
__global__ void k_runtime_index(const float *p, float *out) { runtime_index(p, THREAD, out + THREAD * N); }
__global__ void k_writes(const float *p, float *out) { writes(p, THREAD, out + THREAD * N); }
__global__ void k_branches(const float *p, float *out) { branches(p, THREAD, out + THREAD * N); }
__global__ void k_loops(const float *p, float *out) { loops(p, THREAD, out + THREAD * N); }

static int bad = 0;
static void check(const char *name, void (*k)(const float *, float *), int (*host)(const float *, int, float *)) {
  constexpr int T = 64;
  static float got[T * N], want[T * N];
  float in[9] = {1.5f, 2.25f, 3, 4, 5, 6, 7, 8, 9}, *p, *out;
  cudaMalloc((void **)&p, sizeof in); cudaMalloc((void **)&out, sizeof got);
  cudaMemcpy(p, in, sizeof in, cudaMemcpyHostToDevice); cudaMemset(out, 0, sizeof got);
  k<<<2, T / 2>>>(p, out);
  cudaMemcpy(got, out, sizeof got, cudaMemcpyDeviceToHost);
  memset(want, 0, sizeof want);
  int here = 0;
  for (int t = 0; t < T; t++) host(in, t, want + t * N);
  for (int i = 0; i < T * N; i++)
    if (got[i] != want[i] && here++ < 3) printf("%s: thread %d value %d: got %g, want %g\n", name, i / N, i % N, got[i], want[i]);
  bad += here;
  cudaFree(p); cudaFree(out);
}
int main() {
#define CHECK(f) check(#f, k_##f, [](const float *p, int t, float *o) { return f(p, t, o); })
  CHECK(constant_index); CHECK(runtime_index); CHECK(writes); CHECK(branches); CHECK(loops);
  printf("member ref: %s, %d mismatches\n", cudaGetErrorString(cudaGetLastError()), bad);
}
