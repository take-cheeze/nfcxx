// A kernel written by hand in place of a compiled one (NFCXX_CUDA_NATIVE, docs/notes/cuda-cpu.md; tests/cuda/cpu/run.sh and
// tests/cuda/hexagon/run.sh). The kernel `scale` waits at a barrier, so its compiled form runs as fibers. kernels.c has it by hand:
// that one does the blocks with an even number and adds 1 to what it writes, and leaves the others to the compiled kernel.
// The first argument says which results to expect: "native" or "compiled".
#include <cuda_runtime.h>
#include <cstdio>
#include <cstring>
#include <vector>

constexpr int kBlocks = 6, kThreads = 128, N = kBlocks * kThreads;
struct Scale { float k; int add; };

__global__ void scale(const Scale s, const int *in, int *out, unsigned *sum) {
  __shared__ int total;
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (threadIdx.x == 0) total = 0;
  __syncthreads();
  atomicAdd(&total, in[i]);
  __syncthreads();
  out[i] = (int)(s.k * (float)in[i]) + s.add;
  if (threadIdx.x == 0) sum[blockIdx.x] = (unsigned)total;
}

int main(int argc, char **argv) {
  int n = 0;
  if (cudaGetDeviceCount(&n) != cudaSuccess || n == 0) return 77;
  const bool native = argc > 1 && !std::strcmp(argv[1], "native");
  std::vector<int> in(N), out(N);
  std::vector<unsigned> sum(kBlocks);
  for (int i = 0; i < N; i++) in[i] = (i * 37) % 1001 - 500;
  int *din, *dout;
  unsigned *dsum;
  cudaMalloc(&din, N * 4); cudaMalloc(&dout, N * 4); cudaMalloc(&dsum, kBlocks * 4);
  cudaMemcpy(din, in.data(), N * 4, cudaMemcpyHostToDevice);
  scale<<<kBlocks, kThreads>>>(Scale{3.0f, 7}, din, dout, dsum);
  cudaMemcpy(out.data(), dout, N * 4, cudaMemcpyDeviceToHost);
  cudaMemcpy(sum.data(), dsum, kBlocks * 4, cudaMemcpyDeviceToHost);
  int wrong = 0;
  for (int b = 0; b < kBlocks; b++) {
    unsigned t = 0;
    const int by_hand = native && b % 2 == 0;
    for (int i = b * kThreads; i < (b + 1) * kThreads; i++) { t += (unsigned)in[i]; wrong += out[i] != 3 * in[i] + 7 + by_hand; }
    wrong += sum[b] != t;
  }
  std::printf("%s %s kernel: %d of %d wrong\n", wrong || cudaGetLastError() != cudaSuccess ? "FAIL" : "ok  ", native ? "a hand-written" : "the compiled", wrong, N + kBlocks);
  return wrong != 0;
}
