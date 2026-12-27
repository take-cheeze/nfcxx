// A check that one thread fails alone in a kernel with warp-wide operations (Fn::stop_threads): the thread stores to address 0 and exits,
// so that the grid ends with an error, and nothing after the check runs in that thread. Without a failing thread the results are right, and
// the grid ends well. The half2 comparisons' masks (set.<op>.u32.f16x2) with infinities, NaNs, zeros and denormals.
#include <cuda_runtime.h>
#include <cuda_fp16.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

struct Tab { int v[4]; };

__global__ void pick(const int *idx, const Tab *t, int *out, int *after) {
  const int i = threadIdx.x;
  int s = i;
  if (idx[i] >= 0) {
    s = t->v[idx[i]];  // the bounds check: only the thread whose index is out of range fails
    after[i] = 1;
  }
  out[i] = s + __shfl_xor_sync(0xffffffffu, s, 1) + (__any_sync(0xffffffffu, s == 77) ? 1000 : 0);
}

__global__ void null_one(int *const *p, int *out, int *after) {
  const int i = threadIdx.x;
  int s = i;
  if (i & 1) {
    s = *p[i];
    after[i] = 1;
  }
  out[i] = __shfl_xor_sync(0xffffffffu, s, 1);
}

__global__ void masks(const unsigned *a, const unsigned *b, unsigned *o, int n) {
  for (int i = threadIdx.x; i < n; i += blockDim.x) {
    const __half2 x = *(const __half2 *)&a[i], y = *(const __half2 *)&b[i];
    o[5 * i] = __hgt2_mask(x, y);
    o[5 * i + 1] = __hlt2_mask(x, y);
    o[5 * i + 2] = __hge2_mask(x, y);
    o[5 * i + 3] = __hle2_mask(x, y);
    o[5 * i + 4] = __heq2_mask(x, y);
  }
}

static float half_value(unsigned h) {
  const int e = h >> 10 & 31, m = h & 1023;
  const float v = e == 31 ? (m ? NAN : INFINITY) : e ? ldexpf(1024 + m, e - 25) : ldexpf(m, -24);
  return h & 0x8000 ? -v : v;
}

int main(int argc, char **argv) {
  const char *mode = argc > 1 ? argv[1] : "ok";
  int *idx, *out, *after, **ptr;
  Tab *t;
  cudaMallocManaged((void **)&idx, 32 * 4);
  cudaMallocManaged((void **)&out, 32 * 4);
  cudaMallocHost((void **)&after, 32 * 4);  // still readable after the fault
  cudaMallocManaged((void **)&t, sizeof(Tab));
  cudaMallocManaged((void **)&ptr, 32 * sizeof(int *));
  for (int i = 0; i < 4; i++) t->v[i] = 10 * i + 7;
  for (int i = 0; i < 32; i++) { idx[i] = i % 5 - 1; after[i] = 0; ptr[i] = &idx[i]; }
  if (!strcmp(mode, "bounds")) idx[13] = 1 << 20;
  if (!strcmp(mode, "null")) ptr[13] = 0;
  if (!strcmp(mode, "null")) null_one<<<1, 32>>>(ptr, out, after);
  else pick<<<1, 32>>>(idx, t, out, after);
  const cudaError_t e = cudaDeviceSynchronize();
  if (strcmp(mode, "ok")) {
    const bool ran_on = ((volatile int *)after)[13] != 0;
    printf("check stop %s: %s\n", mode, e == cudaSuccess ? "NO ERROR" : ran_on ? "THE THREAD WENT ON" : "stopped");
    return e == cudaSuccess || ran_on;
  }
  int bad = e != cudaSuccess;
  int s[32], any = 0;
  for (int i = 0; i < 32; i++) { s[i] = i % 5 ? 10 * (i % 5 - 1) + 7 : i; any |= s[i] == 77; }
  for (int i = 0; i < 32; i++) bad += out[i] != s[i] + s[i ^ 1] + (any ? 1000 : 0);
  static const unsigned V[] = {0, 0x8000, 1, 0x8001, 0x3ff, 0x400, 0x3bff, 0x3c00, 0x3c01, 0xbc00, 0xc900, 0x7bff, 0xfbff, 0x7c00, 0xfc00, 0x7e00, 0xfe00, 0x7c01};
  const int m = sizeof V / sizeof *V, n = m * m;
  unsigned *a, *b, *o;
  cudaMallocManaged((void **)&a, 4 * n); cudaMallocManaged((void **)&b, 4 * n); cudaMallocManaged((void **)&o, 20 * n);
  for (int i = 0; i < n; i++) { a[i] = V[i % m] | V[(i * 7 + 3) % m] << 16; b[i] = V[i / m] | V[(i / m * 5 + i) % m] << 16; }
  masks<<<1, 64>>>(a, b, o, n);
  if (cudaDeviceSynchronize() != cudaSuccess) bad++;
  for (int i = 0; i < n; i++) {
    unsigned w[5] = {};
    for (int l = 0; l < 2; l++) {
      const float x = half_value(a[i] >> 16 * l & 0xffff), y = half_value(b[i] >> 16 * l & 0xffff);
      const bool r[5] = {x > y, x < y, x >= y, x <= y, x == y};
      for (int k = 0; k < 5; k++) w[k] |= r[k] ? 0xffffu << 16 * l : 0;
    }
    for (int k = 0; k < 5; k++) bad += o[5 * i + k] != w[k];
  }
  printf("check stop: %d wrong\n", bad);
  return bad != 0;
}
