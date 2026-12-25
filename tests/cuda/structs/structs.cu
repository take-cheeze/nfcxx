// Kernels whose small structs nvcc keeps in registers, each in one of the forms that used to leave them in the stack frame
// (InstantGS's renderCUDA): copies by memcpy, a union read as another type, a struct passed by value to a function and
// indexed there, an address chosen by a condition, an array behind a loop counter of another width, a parameter struct
// indexed by a variable. The bodies are __host__ __device__: the host runs the same code, and the results must be equal.
// The keep* bodies are the near misses, where moving the struct to registers in the simple way would change the result, and
// forms that may keep a frame.
#include <cuda_runtime.h>
#include <stdio.h>
#include <string.h>

struct Row { float c[4]; int n; };
struct Pack { short a, b; int c; };
union Bits { float f; unsigned u; unsigned short h[2]; unsigned char b[4]; };
struct View { float f[2]; int k; __host__ __device__ int get(int i) const { return (int)(f[0] * (float)i + f[1]) + k; } };
struct Views { View v[4]; };
struct Params { float scale[4]; Row row; int bias; };

__host__ __device__ __forceinline__ float sum_row(Row r, int k) { float s = (float)r.n; for (int i = 0; i < 4; i++) s += r.c[i] * (float)(i + k); return s; }

__host__ __device__ __forceinline__ int by_memcpy(int i) {
  int in[4] = {i, i * 3, i ^ 5, 7 - i};
  Row r;
  memcpy(r.c, in, 16);
  r.n = i;
  int back[4];
  memcpy(back, r.c, sizeof back);
  return back[0] + 2 * back[1] + 3 * back[2] + 5 * back[3] + r.n;
}
__host__ __device__ __forceinline__ int by_union(int i) {
  Bits x, y;
  x.f = (float)i * 0.75f;
  y.u = x.u ^ 0x00300000u;
  return (int)(x.u >> 3) + (int)y.f;
}
__host__ __device__ __forceinline__ int by_value(int i) {
  Row r;
  for (int k = 0; k < 4; k++) r.c[k] = (float)(i + k);
  r.n = i;
  return (int)(sum_row(r, 1) + sum_row(r, i & 3));
}
__host__ __device__ __forceinline__ int by_choice(int i) {
  Pack p = {(short)i, (short)(i + 1), i + 2}, q = {(short)(-i), 3, 4};
  Pack s = (i & 1) ? p : q;
  return s.a * 100 + s.b * 10 + s.c;
}
__host__ __device__ __forceinline__ int by_counter(int i) {
  int t[4];
  for (unsigned k = 0; k < sizeof t / sizeof t[0]; k++) t[k] = i * (int)k;
  int s = 0;
  for (int k = 0; k < 4; k++) s = s * 3 + t[k];
  return s;
}
__host__ __device__ __forceinline__ int by_index(int i) {
  int t[4] = {i, i + 10, i + 20, i + 30};
  return t[(i >> 2) & 3] * 7 + t[1];
}
__host__ __device__ __forceinline__ int by_param(const Params &p, int i) { return (int)(p.scale[i & 3] * (float)i + p.row.c[(i >> 1) & 3]) + p.row.n + p.bias; }
// a member function of an element: its this is checked against null
__host__ __device__ __forceinline__ int by_param_this(const Views &p, int i) { int s = 0; for (int v = 0; v < 4; v++) s += p.v[v].get(i) * (v + 1); return s + p.v[i & 3].get(1); }

// the chosen address changes after the choice
__host__ __device__ __forceinline__ int keep_rechosen(int i) {
  int a = i, b = i * 2, c = i * 3;
  int *p = (i & 1) ? &a : &b;
  *p += 1;
  if (i & 2) p = &c;
  *p += 10;
  return a + 100 * b + 10000 * c;
}
// a store through one member seen through the other, in between two reads
__host__ __device__ __forceinline__ int keep_order(int i) {
  Bits x, y;
  x.u = (unsigned)i * 0x01010101u;
  y = x;
  x.b[i & 3] = 0x7f;
  return (int)(x.u - y.u) + y.h[0];
}
// a counter that wraps in its own width
__host__ __device__ __forceinline__ int keep_wrap(int i) {
  int s = 0, n = 0;
  for (unsigned char k = 250; k != 4; k++) { s += k * (i & 7); if (++n > 20) break; }
  return s * 100 + n;
}
// the bytes that no member names
__host__ __device__ __forceinline__ int keep_partial(int i) {
  Pack p = {1, 2, 3}, q = {(short)i, (short)(i * 3), i * 5};
  memcpy(&p.b, &q.b, 6);
  memcpy((char *)&p + 5, (char *)&q, 2);
  return p.a + p.b * 3 + p.c;
}

// a union written a member at a time, a chosen pointer in a variable, a one-byte counter, a store at a variable index
__host__ __device__ __forceinline__ int keep_union(int i) {
  Bits x;
  x.f = (float)i * 0.75f;
  unsigned v = x.u;
  x.h[1] = (unsigned short)(i * 7);
  x.b[0] = (unsigned char)i;
  return (int)(v ^ (x.u * 3u));
}
__host__ __device__ __forceinline__ int keep_choice(int i) {
  Pack p = {(short)i, (short)(i + 1), i + 2}, q = {(short)(-i), 3, 4};
  const Pack *s = (i & 1) ? &p : &q;
  return s->a * 100 + s->b * 10 + s->c;
}
__host__ __device__ __forceinline__ int keep_counter(int i) {
  int t[4];
  for (unsigned char k = 0; k < 4; k++) t[k] = i * k;
  long long s = 0;
  for (long long k = 0; k < 4; k++) s = s * 3 + t[k];
  return (int)s;
}
__host__ __device__ __forceinline__ int keep_index(int i) {
  int t[4] = {i, i + 10, i + 20, i + 30};
  t[i & 3] += 5;
  return t[(i >> 2) & 3] * 7 + t[1];
}

__global__ void k_by_memcpy(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_memcpy(i - 40); }
__global__ void k_by_union(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_union(i - 40); }
__global__ void k_by_value(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_value(i - 40); }
__global__ void k_by_choice(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_choice(i - 40); }
__global__ void k_by_counter(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_counter(i - 40); }
__global__ void k_by_index(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_index(i - 40); }
__global__ void k_keep_rechosen(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_rechosen(i - 40); }
__global__ void k_keep_order(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_order(i - 40); }
__global__ void k_keep_wrap(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_wrap(i - 40); }
__global__ void k_keep_partial(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_partial(i - 40); }
__global__ void k_keep_union(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_union(i - 40); }
__global__ void k_keep_choice(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_choice(i - 40); }
__global__ void k_keep_counter(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_counter(i - 40); }
__global__ void k_keep_index(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_index(i - 40); }
__global__ void k_by_param(Params p, int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_param(p, i); }
__global__ void k_by_param_this(Views p, int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_param_this(p, i - 40); }

static int host_out[256], *dev_out;
static Views views = {{{{1, 2}, 3}, {{4, 5}, 6}, {{7, 8}, 9}, {{10, 11}, 12}}};
static int check(const char *name, int (*f)(int), const Params *p) {
  cudaError_t e = cudaDeviceSynchronize();
  if (e == cudaSuccess) e = cudaMemcpy(host_out, dev_out, sizeof host_out, cudaMemcpyDeviceToHost);
  int bad = 0;
  for (int i = 0; i < 256; i++) bad += host_out[i] != (f ? f(i - 40) : p ? by_param(*p, i) : by_param_this(views, i - 40));
  if (e != cudaSuccess || bad) { printf("%s: %s, %d mismatches\n", name, cudaGetErrorString(e), bad); return 1; }
  return 0;
}
int main() {
  cudaMalloc((void **)&dev_out, sizeof host_out);
  int bad = 0;
  k_by_memcpy<<<4, 64>>>(dev_out); bad += check("by_memcpy", by_memcpy, 0);
  k_by_union<<<4, 64>>>(dev_out); bad += check("by_union", by_union, 0);
  k_by_value<<<4, 64>>>(dev_out); bad += check("by_value", by_value, 0);
  k_by_choice<<<4, 64>>>(dev_out); bad += check("by_choice", by_choice, 0);
  k_by_counter<<<4, 64>>>(dev_out); bad += check("by_counter", by_counter, 0);
  k_by_index<<<4, 64>>>(dev_out); bad += check("by_index", by_index, 0);
  k_keep_rechosen<<<4, 64>>>(dev_out); bad += check("keep_rechosen", keep_rechosen, 0);
  k_keep_order<<<4, 64>>>(dev_out); bad += check("keep_order", keep_order, 0);
  k_keep_wrap<<<4, 64>>>(dev_out); bad += check("keep_wrap", keep_wrap, 0);
  k_keep_partial<<<4, 64>>>(dev_out); bad += check("keep_partial", keep_partial, 0);
  k_keep_union<<<4, 64>>>(dev_out); bad += check("keep_union", keep_union, 0);
  k_keep_choice<<<4, 64>>>(dev_out); bad += check("keep_choice", keep_choice, 0);
  k_keep_counter<<<4, 64>>>(dev_out); bad += check("keep_counter", keep_counter, 0);
  k_keep_index<<<4, 64>>>(dev_out); bad += check("keep_index", keep_index, 0);
  Params p = {{1, 2, 3, 4}, {{5, 6, 7, 8}, 9}, 10};
  k_by_param<<<4, 64>>>(p, dev_out); bad += check("by_param", 0, &p);
  k_by_param_this<<<4, 64>>>(views, dev_out); bad += check("by_param_this", 0, 0);
  printf("structs: %d kernels wrong\n", bad);
  return bad != 0;
}
