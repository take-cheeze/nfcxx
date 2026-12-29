// Kernels with default arguments, launched with some left out: a plain kernel whose defaults are split between a
// declaration and the definition, a template kernel whose default names its parameter, and a launch that gives all.
// Prints "default args: 0 mismatches".
#include <cuda_runtime.h>
#include <stdio.h>

constexpr int STEP = 5;

__global__ void plain(int *out, int scale, int add = STEP, const int *extra = nullptr);
__global__ void plain(int *out, int scale = 3, int add, const int *extra) {
  int i = threadIdx.x;
  out[i] = scale * i + add + (extra ? extra[i] : 0);
}

template <int K>
__global__ void templ(int *out, int k = K, int /* a comment */ more = K * 10  // and another
) {
  out[threadIdx.x] = k + more + (int)threadIdx.x;
}

int main() {
  const int N = 8;
  int *d, h[N], bad = 0;
  cudaMalloc(&d, sizeof h);
  auto check = [&](int mul, int plus) {
    cudaMemcpy(h, d, sizeof h, cudaMemcpyDeviceToHost);
    for (int i = 0; i < N; i++) bad += h[i] != mul * i + plus;
  };
  plain<<<1, N>>>(d, 2);
  check(2, STEP);
  plain<<<1, N>>>(d, 2, 7);
  check(2, 7);
  plain<<<1, N>>>(d, 4, 1, nullptr);
  check(4, 1);
  plain<<<1, N>>>(d, 2, STEP, d);  // out[i] += its value before
  check(2 + 4, STEP + 1);
  templ<3><<<1, N>>>(d);
  check(1, 33);
  templ<4><<<1, N>>>(d, 100);
  check(1, 140);
  printf("default args: %d mismatches\n", bad);
  cudaFree(d);
  return bad != 0;
}
