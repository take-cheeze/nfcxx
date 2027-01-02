// FlashSfM's forms: a launch of one of two kernels chosen by a condition, over several lines, with the kernels' helper
// behind a qualifier macro. Only the chosen kernel runs, the arguments are evaluated once,.
#include <cuda_runtime.h>
#include <stdio.h>

#define TEST_DEV __device__ __forceinline__

TEST_DEV int scale(int v, int by) { return v * by; }

template <int K> __global__ void k_scale(int *out, int add) { out[threadIdx.x] = scale(threadIdx.x, K) + add; }

static int evaluated = 0;
static int once(int v) { evaluated++; return v; }

static int check(const int *d, int by, int add) {
  int h[32], bad = 0;
  cudaMemcpy(h, d, sizeof h, cudaMemcpyDeviceToHost);
  for (int i = 0; i < 32; i++) bad += h[i] != i * by + add;
  return bad;
}

int main() {
  int *d, bad = 0;
  cudaMalloc(&d, 32 * sizeof(int));
  for (int four = 0; four < 2; four++) {
    (four == 1 ? k_scale<4> : k_scale<2>)<<<1, 32>>>(d,
                                                     once(four));
    bad += check(d, four ? 4 : 2, four);
    if (four)
      (four ? k_scale<3>
            : k_scale<5>)<<<1,
                            32>>>(d, once(7));
    else
      bad += 0;
    if (four) bad += check(d, 3, 7);
  }
  bad += evaluated != 3;
  printf("choice launch: %s, %d mismatches\n", cudaGetErrorString(cudaGetLastError()), bad);
  return bad != 0;
}
