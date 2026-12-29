// Operations of a warp on a processor (NFCXX_CUDA_TARGET=cpu and hexagon, docs/notes/cuda-cpu.md): reductions over the whole
// warp, the same one again with other values, two groups of lanes at once, a barrier in between, votes, and lanes that leave
// while the rest go on. A block has 80 threads, so its last warp has 16 lanes. The scheduler works a reduction out once for a
// group and runs the lanes of a warp one after another without coming back in between; this checks every thread's values
// against the host's. Prints the count of values that differ.
#include <cuda_runtime.h>
#include <cstdio>
#include <vector>

constexpr int kBlocks = 6, kThreads = 80, N = kBlocks * kThreads, kOut = 13, kRounds = 3;

__host__ __device__ inline unsigned value(const int i, const int k) {
  unsigned v = (unsigned)i * 2654435761u + (unsigned)k * 40503u + 12345u;
  v ^= v >> 15;
  v *= 2246822519u;
  return v ^ v >> 13;
}
__host__ __device__ inline bool leaves(const int i) { return value(i, 9) % 3 == 0; }

__global__ void warp(unsigned *out) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x, lane = threadIdx.x & 31;
  const int first = i - lane, left = (int)blockDim.x - ((int)threadIdx.x - lane), count = left < 32 ? left : 32;
  const unsigned all = count == 32 ? 0xffffffffu : (1u << count) - 1u;
  unsigned *o = out + kOut * i;
  o[0] = __reduce_max_sync(all, value(i, 0));
  o[1] = __reduce_min_sync(all, value(i, 1));
  o[2] = __reduce_add_sync(all, value(i, 2));
  o[3] = (unsigned)__reduce_max_sync(all, (int)value(i, 3));
  o[4] = (unsigned)__reduce_min_sync(all, (int)value(i, 4));
  unsigned acc = 0;   // the same reduction again and again, each with other values
  for (int r = 0; r < kRounds; r++) acc = acc * 31u + __reduce_max_sync(all, value(i, 20 + r) ^ acc);
  o[5] = acc;
  const unsigned half = all & (lane & 1 ? 0xaaaaaaaau : 0x55555555u);   // even lanes and odd lanes: two groups at once
  o[6] = __reduce_max_sync(half, value(i, 6));
  o[7] = __reduce_add_sync(half, value(i, 7));
  __syncthreads();
  o[8] = __ballot_sync(all, value(i, 8) & 1u);
  o[9] = (unsigned)__any_sync(half, value(i, 13) % 16u == 0u) | (unsigned)__all_sync(half, value(i, 14) % 16u != 0u) << 1;
  if (leaves(i)) {
    o[10] = o[11] = o[12] = 0;
    return;
  }
  unsigned rest = 0;
  for (int l = 0; l < count; l++) rest |= (unsigned)!leaves(first + l) << l;
  o[10] = __reduce_max_sync(rest, value(i, 10));
  o[11] = __reduce_add_sync(rest, value(i, 11));
  o[12] = __match_any_sync(rest, value(i, 12) % 4u);
}

int main() {
  int n = 0;
  if (cudaGetDeviceCount(&n) != cudaSuccess || n == 0) return 77;
  std::vector<unsigned> out(N * kOut), want(N * kOut);
  for (int i = 0; i < N; i++) {
    const int t = i % kThreads, lane = t & 31, first = i - lane, left = kThreads - (t - lane), count = left < 32 ? left : 32;
    unsigned *o = &want[kOut * i];
    const auto over = [&](const int parity, const bool staying, const auto &f) {   // the lanes of i's group
      for (int l = 0; l < count; l++)
        if ((parity < 0 || (l & 1) == parity) && (!staying || !leaves(first + l))) f(first + l, l);
    };
    o[0] = 0; over(-1, false, [&](int j, int) { if (value(j, 0) > o[0]) o[0] = value(j, 0); });
    o[1] = ~0u; over(-1, false, [&](int j, int) { if (value(j, 1) < o[1]) o[1] = value(j, 1); });
    o[2] = 0; over(-1, false, [&](int j, int) { o[2] += value(j, 2); });
    int smax = -2147483647 - 1, smin = 2147483647;
    over(-1, false, [&](int j, int) { const int a = (int)value(j, 3), b = (int)value(j, 4); if (a > smax) smax = a; if (b < smin) smin = b; });
    o[3] = (unsigned)smax; o[4] = (unsigned)smin;
    unsigned acc = 0;
    for (int r = 0; r < kRounds; r++) {
      unsigned m = 0;
      over(-1, false, [&](int j, int) { if ((value(j, 20 + r) ^ acc) > m) m = value(j, 20 + r) ^ acc; });
      acc = acc * 31u + m;
    }
    o[5] = acc;
    o[6] = 0; over(lane & 1, false, [&](int j, int) { if (value(j, 6) > o[6]) o[6] = value(j, 6); });
    o[7] = 0; over(lane & 1, false, [&](int j, int) { o[7] += value(j, 7); });
    o[8] = 0; over(-1, false, [&](int j, int l) { o[8] |= (value(j, 8) & 1u) << l; });
    bool any = false, all = true;
    over(lane & 1, false, [&](int j, int) { any |= value(j, 13) % 16u == 0u; all &= value(j, 14) % 16u != 0u; });
    o[9] = (unsigned)any | (unsigned)all << 1;
    o[10] = o[11] = o[12] = 0;
    if (leaves(i)) continue;
    over(-1, true, [&](int j, int l) {
      if (value(j, 10) > o[10]) o[10] = value(j, 10);
      o[11] += value(j, 11);
      if (value(j, 12) % 4u == value(i, 12) % 4u) o[12] |= 1u << l;
    });
  }
  unsigned *d;
  cudaMalloc(&d, N * kOut * 4);
  cudaMemset(d, 0xee, N * kOut * 4);
  warp<<<kBlocks, kThreads>>>(d);
  cudaMemcpy(out.data(), d, N * kOut * 4, cudaMemcpyDeviceToHost);
  if (cudaGetLastError() != cudaSuccess) { std::printf("FAIL the kernel did not run\n"); return 1; }
  int bad = 0;
  for (int i = 0; i < N * kOut; i++)
    if (out[i] != want[i] && bad++ < 8)
      std::printf("thread %d (lane %d) value %d: %08x, not %08x\n", i / kOut, i / kOut % kThreads & 31, i % kOut, out[i], want[i]);
  std::printf("warp: %d of %d values differ\n", bad, N * kOut);
  return bad != 0;
}
