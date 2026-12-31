// What device code may use on a processor besides a GPU's subset: printf, calls through pointers to functions, variable-length
// arrays, alloca, bit-fields, virtual calls, constant tables of pointers to functions, structs through pointers to functions.
#include <cuda_runtime.h>
#include <stdio.h>
#include <new>

struct Bits { unsigned a : 3; unsigned b : 13; int c : 7; unsigned d : 9; };
__device__ int twice(int x) { return 2 * x; }
__device__ int plus7(int x) { return x + 7; }
__device__ int apply(int (*f)(int), int x) { return f(x); }
// virtual calls: the tables of the classes are constant data of the module, with the addresses of its functions
struct Shape {
  int k = 3;
  __device__ virtual int area(int x) const { return x; }
  __device__ virtual int id() const { return 1; }
};
struct Sq : Shape {
  __device__ int area(int x) const override { return x * x + k; }
  __device__ int id() const override { return 2; }
};
struct Tri : Shape {
  __device__ int area(int x) const override { return x * x / 2 - k; }
};
__device__ int use(const Shape &s, int x) { return s.area(x) * 10 + s.id(); }
// tables of pointers to functions, of three kinds of declaration
struct Op { int (*f)(int); int bias; };
typedef int (*Fn)(int);
__device__ int minus9(int x) { return x - 9; }
__device__ int (*const table[3])(int) = {plus7, twice, minus9};
__device__ const Fn table2[2] = {minus9, twice};
__device__ const Op ops[2] = {{twice, 5}, {minus9, -5}};

__global__ void k_virt(int *p, int n) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  Sq a;
  Tri b;
  Shape c;
  const Shape *s = i % 3 == 0 ? (const Shape *)&a : i % 3 == 1 ? (const Shape *)&b : &c;
  p[i] = use(*s, i);
}
__global__ void k_table(int *p, int n) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i < n) p[i] = table[i % 3](i) + ops[i & 1].f(i) + ops[i & 1].bias + table2[(i >> 1) & 1](i);
}

// structs passed and returned through a pointer to a function (a small one, and one that goes in memory), a class template
// whose parameter is written `class`, and alloca
struct Small { float x, y; };
struct Big { int v[9]; long sum; };
__device__ float small_dot(Small a, int i) { return a.x * i + a.y; }
__device__ float small_sub(Small a, int i) { return a.x - a.y * i; }
__device__ Small small_make(int i) { return Small{(float)i, 2.0f}; }
__device__ Small small_swap(int i) { return Small{2.0f, (float)i}; }
__device__ long big_sum(Big b, int i) { long s = b.sum; for (int k = 0; k < 9; k++) s += b.v[k] * (i + k); b.v[0] = -1; return s; }
__device__ long big_last(Big b, int i) { return b.v[8] * 1000L + b.sum + i; }
__device__ Big big_make(int i) { Big b; for (int k = 0; k < 9; k++) b.v[k] = i + k; b.sum = 9L * i + 36; return b; }
__device__ Big big_rev(int i) { Big b; for (int k = 0; k < 9; k++) b.v[k] = i - k; b.sum = 9L * i - 36; return b; }
template <class T, int N> struct Ring {
  T v[N];
  __device__ T sum() const { T s = 0; for (int k = 0; k < N; k++) s += v[k]; return s; }
};
// a class template with default parameters and no device member, a constant object initialized in braces, placement new
template <class T = int, int N = 2> struct Plain { T v[N]; };
struct Pt { int x, y; };
static constexpr Pt origin{3, 4};
struct Doubled { int v; __device__ Doubled(int x) : v(2 * x) {} };
__global__ void k_more(long *p, int n) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  float (*sf)(Small, int) = (i & 1) ? small_dot : small_sub;
  Small (*sm)(int) = (i & 2) ? small_make : small_swap;
  long (*bf)(Big, int) = (i & 1) ? big_sum : big_last;
  Big (*bm)(int) = (i & 2) ? big_make : big_rev;
  Big b = bm(i);
  const long r = bf(b, i) + b.v[0];   // (the callee's copy is its own)
  Ring<int, 3> ring{{i, 2 * i, 1}};
  int *a = (int *)alloca((i % 8 + 1) * sizeof(int));
  for (int k = 0; k <= i % 8; k++) a[k] = k * i;
  Plain<> plain{{i, 1}};
  alignas(8) char room[8];
  const Doubled *made = new (room) Doubled(i);
  p[i] = r + (long)(sf(sm(i), i) * 4) + ring.sum() + a[i % 8] + plain.v[0] + plain.v[1] + origin.x + origin.y + made->v;
}

__global__ void k_printf(int n, float f, long big) {
  if (threadIdx.x < n) printf("thread %d value %.2f big %ld %5s|%-4u|%c 100%%\n", (int)threadIdx.x, f, big + threadIdx.x, "str", 7u, 'x');
}
__global__ void k_bits(Bits *p, int n) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i < n) { Bits b = p[i]; b.a = b.a + 1; b.b = b.b * 3; b.c = -b.c; b.d ^= 0x155; p[i] = b; }
}
__global__ void k_fn(int *p, int n) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  int (*f)(int) = (i & 1) ? twice : plus7;
  if (i < n) p[i] = apply(f, p[i]) + f(1);
}
__global__ void k_vla(int *p, int n, int m) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  int t[m + (i & 3)];
  for (int k = 0; k < m; k++) t[k] = k * i;
  __syncthreads();   // (the arrays are on stacks of the threads' own)
  int s = 0;
  for (int k = 0; k < m; k++) s += t[m - 1 - k] * (k + 1);
  if (i < n) p[i] = s;
}

static Big big_make_host(int i) { Big b; for (int k = 0; k < 9; k++) b.v[k] = i + k; b.sum = 9L * i + 36; return b; }
static Big big_rev_host(int i) { Big b; for (int k = 0; k < 9; k++) b.v[k] = i - k; b.sum = 9L * i - 36; return b; }
int main() {
  const int n = 1000;
  int wrong = 0;
  k_printf<<<1, 4>>>(3, 1.5f, 5000000000L);
  cudaDeviceSynchronize();
  Bits *b, hb[n];
  int *v, hv[n];
  cudaMalloc(&b, n * sizeof(Bits));
  cudaMalloc(&v, n * sizeof(int));
  for (int i = 0; i < n; i++) hb[i].a = i, hb[i].b = i * 5, hb[i].c = i % 100 - 50, hb[i].d = i;
  cudaMemcpy(b, hb, sizeof hb, cudaMemcpyHostToDevice);
  k_bits<<<(n + 63) / 64, 64>>>(b, n);
  cudaMemcpy(hb, b, sizeof hb, cudaMemcpyDeviceToHost);
  for (int i = 0; i < n; i++) {
    Bits w;
    w.a = i, w.b = i * 5, w.c = i % 100 - 50, w.d = i;
    w.a = w.a + 1, w.b = w.b * 3, w.c = -w.c, w.d ^= 0x155;
    wrong += hb[i].a != w.a || hb[i].b != w.b || hb[i].c != w.c || hb[i].d != w.d;
  }
  for (int i = 0; i < n; i++) hv[i] = i;
  cudaMemcpy(v, hv, sizeof hv, cudaMemcpyHostToDevice);
  k_fn<<<(n + 63) / 64, 64>>>(v, n);
  cudaMemcpy(hv, v, sizeof hv, cudaMemcpyDeviceToHost);
  for (int i = 0; i < n; i++) wrong += hv[i] != ((i & 1) ? 2 * i + 2 : i + 7 + 8);
  k_vla<<<(n + 63) / 64, 64>>>(v, n, 37);
  cudaMemcpy(hv, v, sizeof hv, cudaMemcpyDeviceToHost);
  for (int i = 0; i < n; i++) {
    int s = 0;
    for (int k = 0; k < 37; k++) s += (36 - k) * i * (k + 1);
    wrong += hv[i] != s;
  }
  k_virt<<<(n + 63) / 64, 64>>>(v, n);
  cudaMemcpy(hv, v, sizeof hv, cudaMemcpyDeviceToHost);
  for (int i = 0; i < n; i++) {
    const int area = i % 3 == 0 ? i * i + 3 : i % 3 == 1 ? i * i / 2 - 3 : i;
    wrong += hv[i] != area * 10 + (i % 3 == 0 ? 2 : 1);
  }
  k_table<<<(n + 63) / 64, 64>>>(v, n);
  cudaMemcpy(hv, v, sizeof hv, cudaMemcpyDeviceToHost);
  for (int i = 0; i < n; i++) {
    const int t = i % 3 == 0 ? i + 7 : i % 3 == 1 ? 2 * i : i - 9, o = (i & 1) ? i - 9 - 5 : 2 * i + 5, u = ((i >> 1) & 1) ? 2 * i : i - 9;
    wrong += hv[i] != t + o + u;
  }
  long *m, hm[n];
  cudaMalloc(&m, sizeof hm);
  k_more<<<(n + 63) / 64, 64>>>(m, n);
  cudaMemcpy(hm, m, sizeof hm, cudaMemcpyDeviceToHost);
  for (int i = 0; i < n; i++) {
    Big b = (i & 2) ? big_make_host(i) : big_rev_host(i);
    long r = b.v[0];
    if (i & 1) { r += b.sum; for (int k = 0; k < 9; k++) r += b.v[k] * (i + k); }
    else r += b.v[8] * 1000L + b.sum + i;
    const Small s = (i & 2) ? Small{(float)i, 2.0f} : Small{2.0f, (float)i};
    const float f = (i & 1) ? s.x * i + s.y : s.x - s.y * i;
    wrong += hm[i] != r + (long)(f * 4) + 3 * i + 1 + (i % 8) * i + i + 1 + 7 + 2 * i;
  }
  printf("language: %d wrong\n", wrong);
  return wrong != 0;
}
