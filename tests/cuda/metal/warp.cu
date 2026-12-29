// Warp operations after the lanes of a warp went different ways (a branch, a loop of a different length in each lane), in a
// loop of rounds, as InstantGS's large splat walk has them. Each value is checked against the host's.
#include <cuda_runtime.h>
#include <cstdio>
#include <vector>

constexpr int kThreads = 128, kWarps = kThreads / 32, kRounds = 6, kOut = 10;
constexpr unsigned kFull = 0xffffffffu;

__host__ __device__ inline unsigned mix(unsigned t, unsigned round) {
  unsigned x = t * 747796405u + round * 2891336453u + 12345u;
  x = ((x >> ((x >> 28u) + 4u)) ^ x) * 277803737u;
  return (x >> 22u) ^ x;
}

template <typename T, int WIDTH = 32>
__device__ __forceinline__ T warpInclusiveSum(const T value, const int lane) {
  T inclusive = value;
#pragma unroll
  for (int d = 1; d < WIDTH; d <<= 1) {
    const T up = __shfl_up_sync(kFull, inclusive, d);
    if (lane >= d) inclusive += up;
  }
  return inclusive;
}

struct Shared {
  unsigned total[kWarps];
  unsigned value[kThreads];
};

__global__ void warp(unsigned *out) {
  __shared__ Shared sh;
  const int tid = threadIdx.x, lane = tid & 31, w = tid >> 5;
  const unsigned t = blockIdx.x * kThreads + tid;
  unsigned carry = 0u;
  for (int round = 0; round < kRounds; ++round) {
    unsigned *o = out + ((size_t)t * kRounds + round) * kOut;
    const unsigned x = mix(t, (unsigned)round);
    const unsigned c = (x & 7u) > 4u ? 0u : (x & 7u);
    const bool pred = (x >> 3 & 1u) != 0u;
    sh.value[tid] = x;
    const int counted = __syncthreads_count(pred);
    o[0] = (unsigned)counted + (counted > 0 ? sh.value[counted - 1] : carry);
    const unsigned inclusive = __any_sync(kFull, c != 0u) ? warpInclusiveSum(c, lane) : c;
    o[1] = inclusive;
    if (lane == 31) sh.total[w] = inclusive;
    __syncthreads();
    const unsigned warp_total = lane < kWarps ? sh.total[lane] : 0u;
    const unsigned through = warpInclusiveSum<unsigned, kWarps>(warp_total, lane);
    o[2] = __shfl_sync(kFull, through - warp_total, w);
    const unsigned round_total = __shfl_sync(kFull, through, kWarps - 1);
    o[3] = round_total;
    unsigned acc = x >> 9;
    for (unsigned j = (unsigned)lane; j < c * 7u; j += 3u) acc += j * 31u;   // a different number of turns in each lane
    o[4] = __ballot_sync(kFull, (acc & 1u) != 0u);
    o[5] = __reduce_max_sync(kFull, acc);
    o[6] = __shfl_down_sync(kFull, acc, 1) + 3u * __shfl_xor_sync(kFull, acc, 5);
    const unsigned active = __ballot_sync(kFull, pred);
    o[7] = active;
    o[8] = 0u;
    if (pred) o[8] = __ballot_sync(active, c > 2u) + (__all_sync(active, c < 5u) ? 1u << 31 : 0u) * 0u + __popc(__match_any_sync(active, c));
    o[9] = carry;
    carry += round_total;
    __syncthreads();
  }
}

int main() {
  void *probe = nullptr;
  if (cudaMalloc(&probe, 16) != cudaSuccess) return 77;   // no device
  cudaFree(probe);
  const int blocks = 53, n = blocks * kThreads;
  std::vector<unsigned> got((size_t)n * kRounds * kOut), want(got.size());
  unsigned *d;
  cudaMalloc(&d, got.size() * 4);
  warp<<<blocks, kThreads>>>(d);
  cudaMemcpy(got.data(), d, got.size() * 4, cudaMemcpyDeviceToHost);
  for (int b = 0; b < blocks; b++) {
    unsigned carry = 0;
    for (int round = 0; round < kRounds; round++) {
      unsigned x[kThreads], c[kThreads], acc[kThreads], inc[kThreads], total[kWarps], through[kWarps];
      bool pred[kThreads];
      int counted = 0;
      for (int i = 0; i < kThreads; i++) {
        x[i] = mix((unsigned)(b * kThreads + i), (unsigned)round);
        c[i] = (x[i] & 7u) > 4u ? 0u : (x[i] & 7u);
        pred[i] = (x[i] >> 3 & 1u) != 0u;
        counted += pred[i];
        acc[i] = x[i] >> 9;
        for (unsigned j = (unsigned)(i & 31); j < c[i] * 7u; j += 3u) acc[i] += j * 31u;
      }
      unsigned sum = 0;
      for (int w = 0; w < kWarps; w++) {
        unsigned s = 0;
        for (int l = 0; l < 32; l++) inc[w * 32 + l] = s += c[w * 32 + l];
        total[w] = s;
        through[w] = sum += s;
      }
      for (int i = 0; i < kThreads; i++) {
        const int w = i >> 5, l = i & 31;
        unsigned *o = want.data() + ((size_t)(b * kThreads + i) * kRounds + round) * kOut;
        o[0] = (unsigned)counted + (counted > 0 ? x[counted - 1] : carry);
        o[1] = inc[i];
        o[2] = through[w] - total[w];
        o[3] = sum;
        unsigned ballot = 0, mx = 0, active = 0, big = 0, same = 0;
        for (int m = 0; m < 32; m++) {
          ballot |= (acc[w * 32 + m] & 1u) << m;
          mx = acc[w * 32 + m] > mx ? acc[w * 32 + m] : mx;
          active |= (unsigned)pred[w * 32 + m] << m;
          big |= (unsigned)(pred[w * 32 + m] && c[w * 32 + m] > 2u) << m;
          same += pred[w * 32 + m] && c[w * 32 + m] == c[i];
        }
        o[4] = ballot;
        o[5] = mx;
        o[6] = (l + 1 < 32 ? acc[i + 1] : acc[i]) + 3u * acc[w * 32 + (l ^ 5)];
        o[7] = active;
        o[8] = pred[i] ? big + same : 0u;
        o[9] = carry;
      }
      carry += sum;
    }
  }
  static const char *const names[kOut] = {"__syncthreads_count", "a sum over the warp", "a shuffle from the lane of the warp's number", "a shuffle from a lane that is a constant",
                                          "a ballot after a loop", "__reduce_max_sync", "shuffles down and xor", "a ballot", "a ballot and a match in a branch", "a value kept over rounds"};
  int wrong = 0;
  for (int k = 0; k < kOut; k++) {
    int bad = 0;
    for (size_t i = k; i < got.size(); i += kOut) bad += got[i] != want[i];
    if (bad) std::printf("FAIL %s: %d of %d wrong\n", names[k], bad, n * kRounds);
    wrong += bad;
  }
  std::printf("%s warp operations after the lanes went different ways: %d wrong\n", wrong ? "FAIL" : "ok  ", wrong);
  return wrong != 0;
}
