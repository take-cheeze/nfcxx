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

// A matrix whose columns and components are chosen by a switch (InstantGS's vec3 and mat3), indexed by unrolled loops
struct V3 {
  float x, y, z;
  __host__ __device__ __forceinline__ float &operator[](int i) { switch (i) { default: case 0: return x; case 1: return y; case 2: return z; } }
  __host__ __device__ __forceinline__ const float &operator[](int i) const { switch (i) { default: case 0: return x; case 1: return y; case 2: return z; } }
  __host__ __device__ __forceinline__ V3 &operator+=(const V3 &o) { x += o.x; y += o.y; z += o.z; return *this; }
};
struct M3 {
  V3 c[3];
  __host__ __device__ __forceinline__ V3 &operator[](const int i) { return c[i]; }
  __host__ __device__ __forceinline__ const V3 &operator[](const int i) const { return c[i]; }
};
__host__ __device__ __forceinline__ M3 transposed(const M3 &m) {
  M3 r;
  #pragma unroll
  for (int i = 0; i < 3; i++)
    #pragma unroll
    for (int j = 0; j < 3; j++) r[i][j] = m[j][i];
  return r;
}
__host__ __device__ __forceinline__ int by_matrix(int i) {
  M3 m;
  #pragma unroll
  for (int k = 0; k < 3; k++) { m[k][0] = (float)(i + k); m[k][1] = (float)(i * k); m[k][2] = (float)(k - 2 * i); }
  M3 t = transposed(m);
  V3 s = {0, 0, 0};
  #pragma unroll
  for (int k = 0; k < 3; k++) { t[k] += m[2 - k]; s += t[k]; }
  return (int)(s.x + 2 * s.y + 3 * s.z);
}
// Zeroed a word at a time, with a bool in it, and written only under a condition
struct Act { V3 scale; float inv; bool clamped; };
__host__ __device__ __forceinline__ Act activate(int i) { return {{(float)i, (float)(i + 1), (float)(i * 2)}, (float)(i & 7), (i & 3) == 1}; }
__host__ __device__ __forceinline__ int by_zeroed(int i) {
  Act a{};
  if (i & 4) a = activate(i);
  return (int)(a.scale.x + a.scale.y * a.inv + (a.clamped ? 100.f : a.scale.z)) + (a.clamped ? 7 : 0);
}
// A continue in an unrolled loop over local arrays: alone, at the end of a longer arm, in both arms, and in a block
__host__ __device__ __forceinline__ int by_continue(int i) {
  bool live[4];
  int word[4], sum = 0;
  #pragma unroll
  for (int k = 0; k < 4; k++) { live[k] = ((i >> k) & 1) != 0; word[k] = 0; if (!live[k]) continue; word[k] = i * k + 1; }
  #pragma unroll
  for (int k = 0; k < 4; k++) {
    if (word[k] > 40) { sum += 1000; { continue; } } else if (!live[k]) { sum += 3; continue; }
    if (word[k] & 1) sum += word[k]; else { sum -= word[k]; sum += 5; }
    sum ^= k;
  }
  return sum;
}
// A continue in an arm that may also reach what follows the if
__host__ __device__ __forceinline__ int keep_continue(int i) {
  int word[4], sum = 0;
  #pragma unroll
  for (int k = 0; k < 4; k++) word[k] = i * k + 1;
  #pragma unroll
  for (int k = 0; k < 4; k++) {
    if (word[k] & 1) sum += word[k]; else { sum -= word[k]; if (i & 16) continue; sum += 5; }
    sum ^= k;
  }
  return sum;
}
// A lambda that reads local structs, called through a function that takes it
struct Rec { unsigned word; float scale; };
template <class F> __host__ __device__ __forceinline__ float over(const F &f, int n) { float s = 0; for (int k = 0; k < n; k++) s += f(k); return s; }
__host__ __device__ __forceinline__ int by_lambda(int i) {
  Rec r = {(unsigned)i * 2654435761u, 0.5f};
  float d[3] = {(float)i, (float)(i + 3), (float)(i * i)};
  auto f = [&](int k) { signed char b = (signed char)(r.word >> (8 * k)); return (float)b * r.scale + d[k]; };
  return (int)(over(f, 3) * 2.f);
}
// One of two structs that functions return, by a condition
__host__ __device__ __forceinline__ View view_of(int i) { View v = {{(float)i, 2.f}, i & 3}; return v; }
__host__ __device__ __forceinline__ int by_returned(int i) {
  const View v[2] = {(i & 1) ? view_of(i) : view_of(3), (i & 2) ? view_of(-i) : view_of(i + 1)};
  return v[0].get(2) + 3 * v[1].get(i & 7);
}
// Switches on constants that are more than one case: fall through, the default in the middle, no case at all, a break in an
// if, and a loop left from its middle
__host__ __device__ __forceinline__ int cases(int k, int i) {
  int r = i;
  switch (k) { case 0: r += 1; case 1: r *= 3; break; default: r -= 7; case 2: r ^= 5; if (i & 1) break; r += 11; break; case 3: { r = -r; } }
  switch (k) { case 7: r = 0; }
  return r;
}
__host__ __device__ __forceinline__ int keep_cases(int i) {
  int s = 0;
  #pragma unroll
  for (int k = 0; k < 4; k++) s = s * 5 + cases(k, i);
  s += cases(9, i);
  #pragma unroll
  for (int k = 0; k < 4; k++) { if (((i >> k) & 3) == 3) break; s += k + 1; }
  do { s += 2; if (i & 8) break; s *= 2; } while (0);
  return s;
}

// A struct of words whose parts are copied at several sizes (the rows and colors of InstantGS's forward pass)
struct Word { unsigned v; };
struct alignas(16) Colors { Word rg[2], ba[2]; };
struct Ends { Word lo, hi; };
struct Pair { Colors colors; Ends ends; };
__host__ __device__ __forceinline__ Pair make_pair_of(const Colors *c, int j, unsigned e) { return {c[j], {{e}, {e ^ 5u}}}; }
__host__ __device__ __forceinline__ unsigned mix(Word a, Word b, unsigned k) { return a.v * k + (b.v ^ k); }
__host__ __device__ __forceinline__ unsigned mix_pair(const Pair p, bool second) {
  unsigned r = 0;
  if (p.ends.lo.v & 1u) r = mix(p.colors.rg[0], p.colors.ba[0], 3u);
  if (second) r = r * 7u + mix(p.colors.rg[1], p.colors.ba[1], p.ends.hi.v);
  return r;
}
__host__ __device__ int by_words(const Colors *c, int x) {
  unsigned r = 0;
  for (int j = 0; j < (x & 7); j++) {
    const Pair p = make_pair_of(c, j, (unsigned)(x + j));
    r = r * 31u + mix_pair(p, x & 8);
  }
  return (int)r;
}

// The low bits of a counter that starts at 0 and goes by 16 are known, in each of the uses below (pathb-ptx-emit's fold_ranges)
__host__ __device__ int by_steps(int x) {
  int s = 0;
  for (int j = 0; j < x; j += 16) s = s * 3 + (j >> 1 & 1) + (j + 2 >> 1 & 1) * 5 + (j + 6 & 7) * 7 + (j * 4 + 3 & 31 | 0);
  return s;
}
// and here they are not, or not all: other starts, steps that a condition or a negative value decides, a shift that brings
// unknown bits down, 64 bits, a counter that is written on two ways
__host__ __device__ int keep_steps(int x) {
  int s = 0;
  for (int j = x; j < x + 70; j += 16) s = s * 3 + (j >> 1 & 1) + (j & 15);
  for (int j = 3; j < x; j += 16) s = s * 3 + (j & 15) + (j >> 4 & 1) + (j >> 1 & 7);
  for (int j = 0; j > -x; j -= 6) s = s * 5 + (j & 1) + (j >> 1 & 1) + (j & 7);
  int k = 8;
  for (int j = 0; j < 9; j++) {
    if (x >> j & 1) k += 4;
    s = s * 3 + (k & 7) + (k & 3) + (k >> 2 & 1);
    if (j == (x & 7)) k = k * 2 + 1;
  }
  long long w = 16;
  for (int j = 0; j < (x & 15); j++) { w = w * 48 + 32; s ^= (int)(w >> 4 & 7) + (int)(w >> 33 & 3) + (int)(w & 31); }
  unsigned m = (unsigned)x << 5, q = x > 9 ? 12u : 4u;
  s = s * 3 + (int)(m & 31) + (int)((m | 9) & 15) + (int)((m ^ 6) & 31) + (int)((m >> 5) & 1) + (int)(q & 7) + (int)(q & 15);
  for (int j = x - x % 16; j < x + 40; j += 8) s = s * 3 + (j & 15) + ((x > 20 ? j : j + 4) & 7);
  return s;
}

__global__ void k_by_memcpy(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_memcpy(i - 40); }
__global__ void k_by_union(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_union(i - 40); }
__global__ void k_by_value(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_value(i - 40); }
__global__ void k_by_choice(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_choice(i - 40); }
__global__ void k_by_counter(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_counter(i - 40); }
__global__ void k_by_index(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_index(i - 40); }
__global__ void k_by_matrix(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_matrix(i - 40); }
__global__ void k_by_zeroed(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_zeroed(i - 40); }
__global__ void k_by_continue(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_continue(i - 40); }
__global__ void k_by_lambda(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_lambda(i - 40); }
__global__ void k_by_returned(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_returned(i - 40); }
__global__ void k_keep_continue(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_continue(i - 40); }
__global__ void k_keep_cases(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_cases(i - 40); }
__global__ void k_keep_rechosen(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_rechosen(i - 40); }
__global__ void k_keep_order(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_order(i - 40); }
__global__ void k_keep_wrap(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_wrap(i - 40); }
__global__ void k_keep_partial(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_partial(i - 40); }
__global__ void k_keep_union(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_union(i - 40); }
__global__ void k_keep_choice(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_choice(i - 40); }
__global__ void k_keep_counter(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_counter(i - 40); }
__global__ void k_keep_index(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_index(i - 40); }
__global__ void k_by_words(const Colors *c, int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_words(c, i); }
__global__ void k_by_steps(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_steps(i - 40); }
__global__ void k_keep_steps(int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = keep_steps(i - 40); }
__global__ void k_by_param(Params p, int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_param(p, i); }
__global__ void k_by_param_this(Views p, int *out) { int i = threadIdx.x + blockIdx.x * blockDim.x; out[i] = by_param_this(p, i - 40); }

static int host_out[256], *dev_out;
static Colors colors[8];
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
  k_by_matrix<<<4, 64>>>(dev_out); bad += check("by_matrix", by_matrix, 0);
  k_by_zeroed<<<4, 64>>>(dev_out); bad += check("by_zeroed", by_zeroed, 0);
  k_by_continue<<<4, 64>>>(dev_out); bad += check("by_continue", by_continue, 0);
  k_by_lambda<<<4, 64>>>(dev_out); bad += check("by_lambda", by_lambda, 0);
  k_by_returned<<<4, 64>>>(dev_out); bad += check("by_returned", by_returned, 0);
  k_keep_continue<<<4, 64>>>(dev_out); bad += check("keep_continue", keep_continue, 0);
  k_keep_cases<<<4, 64>>>(dev_out); bad += check("keep_cases", keep_cases, 0);
  k_keep_rechosen<<<4, 64>>>(dev_out); bad += check("keep_rechosen", keep_rechosen, 0);
  k_keep_order<<<4, 64>>>(dev_out); bad += check("keep_order", keep_order, 0);
  k_keep_wrap<<<4, 64>>>(dev_out); bad += check("keep_wrap", keep_wrap, 0);
  k_keep_partial<<<4, 64>>>(dev_out); bad += check("keep_partial", keep_partial, 0);
  k_keep_union<<<4, 64>>>(dev_out); bad += check("keep_union", keep_union, 0);
  k_keep_choice<<<4, 64>>>(dev_out); bad += check("keep_choice", keep_choice, 0);
  k_keep_counter<<<4, 64>>>(dev_out); bad += check("keep_counter", keep_counter, 0);
  k_keep_index<<<4, 64>>>(dev_out); bad += check("keep_index", keep_index, 0);
  k_by_steps<<<4, 64>>>(dev_out); bad += check("by_steps", by_steps, 0);
  k_keep_steps<<<4, 64>>>(dev_out); bad += check("keep_steps", keep_steps, 0);
  Colors *dev_colors;
  for (int i = 0; i < 8; i++) for (int j = 0; j < 2; j++) colors[i].rg[j].v = 0x9e3779b9u * (unsigned)(4 * i + j + 1), colors[i].ba[j].v = 0x85ebca6bu * (unsigned)(4 * i + j + 3);
  cudaMalloc((void **)&dev_colors, sizeof colors);
  cudaMemcpy(dev_colors, colors, sizeof colors, cudaMemcpyHostToDevice);
  k_by_words<<<4, 64>>>(dev_colors, dev_out); bad += check("by_words", [](int i) { return by_words(colors, i + 40); }, 0);
  Params p = {{1, 2, 3, 4}, {{5, 6, 7, 8}, 9}, 10};
  k_by_param<<<4, 64>>>(p, dev_out); bad += check("by_param", 0, &p);
  k_by_param_this<<<4, 64>>>(views, dev_out); bad += check("by_param_this", 0, 0);
  printf("structs: %d kernels wrong\n", bad);
  return bad != 0;
}
