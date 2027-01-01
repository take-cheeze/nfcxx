// __match_any_sync in warps whose lanes have different values, then a shuffle from its leader, as InstantGS's tile schedule
// uses them. (Metal's compiler does not keep the lanes that left a loop out of simd_broadcast_first.)
#include <cuda_runtime.h>
#include <cstdio>
#include <cstdlib>
#include <vector>

__global__ void match(const unsigned *in, unsigned *peers_out, unsigned *base_out, unsigned *used, int n) {
  const int t = (int)(blockIdx.x * blockDim.x + threadIdx.x);
  const bool valid = t < n;
  const unsigned active = __ballot_sync(0xffffffffu, valid);
  if (valid) {
    const unsigned b = in[t];
    const unsigned lane = threadIdx.x & 31u;
    const unsigned peers = __match_any_sync(active, b);
    const unsigned leader = (unsigned)__ffs((int)peers) - 1u;
    const unsigned rank = (unsigned)__popc(peers & ((1u << lane) - 1u));
    unsigned base = 0u;
    if (lane == leader) base = atomicAdd(&used[b], (unsigned)__popc(peers));
    base = __shfl_sync(peers, base, (int)leader);
    peers_out[t] = peers;
    base_out[t] = base + rank;
  }
}

int main() {
  const int threads = 256, n = 256 * 37 - 100, bins = 61;
  int wrong = 0;
  {
    void *probe = nullptr;
    if (cudaMalloc(&probe, 16) != cudaSuccess) return 77;   // no device
    cudaFree(probe);
  }
  for (int round = 0; round < 5; round++) {
    std::vector<unsigned> in(n), peers(n), base(n);
    for (int i = 0; i < n; i++) in[i] = round == 0 ? 7u : round == 1 ? (unsigned)(i % 32) : (unsigned)(std::rand() % (round == 2 ? 3 : bins));
    unsigned *d_in, *d_peers, *d_base, *d_used;
    cudaMalloc(&d_in, n * 4); cudaMalloc(&d_peers, n * 4); cudaMalloc(&d_base, n * 4); cudaMalloc(&d_used, bins * 4);
    cudaMemcpy(d_in, in.data(), n * 4, cudaMemcpyHostToDevice); cudaMemset(d_used, 0, bins * 4);
    match<<<(n + threads - 1) / threads, threads>>>(d_in, d_peers, d_base, d_used, n);
    cudaMemcpy(peers.data(), d_peers, n * 4, cudaMemcpyDeviceToHost); cudaMemcpy(base.data(), d_base, n * 4, cudaMemcpyDeviceToHost);
    int bad_peers = 0, bad_slots = 0;
    for (int w = 0; w * 32 < n; w++)
      for (int l = 0; l < 32 && w * 32 + l < n; l++) {
        unsigned want = 0;
        for (int m = 0; m < 32 && w * 32 + m < n; m++) want |= (unsigned)(in[w * 32 + m] == in[w * 32 + l]) << m;
        bad_peers += peers[w * 32 + l] != want;
      }
    // base + rank: each value's slots are 0..count-1, each once
    std::vector<std::vector<char>> seen(bins);
    std::vector<int> count(bins, 0);
    for (int i = 0; i < n; i++) count[in[i]]++;
    for (int b = 0; b < bins; b++) seen[b].assign(count[b], 0);
    for (int i = 0; i < n; i++) { if (base[i] >= (unsigned)count[in[i]] || seen[in[i]][base[i]]++) bad_slots++; }
    std::printf("round %d: %d of %d peers wrong, %d slots wrong\n", round, bad_peers, n, bad_slots);
    wrong += bad_peers + bad_slots;
    cudaFree(d_in); cudaFree(d_peers); cudaFree(d_base); cudaFree(d_used);
  }
  std::printf("%s match_any and a shuffle from its leader: %d wrong\n", wrong ? "FAIL" : "ok  ", wrong);
  return wrong != 0;
}
