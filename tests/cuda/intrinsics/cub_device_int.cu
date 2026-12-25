// The integer device-wide CUB algorithms of lib/cuda/cub/device.cu: DeviceScan of 4- and 8-byte integers (in place too),
// DeviceSelect::Flagged and ::If over a CountingInputIterator, and DeviceRadixSort::SortPairs of unsigned keys on a bit
// range, against the host.
#include <cuda_runtime.h>
#include <cub/device/device_scan.cuh>
#include <cub/device/device_select.cuh>
#include <cub/device/device_radix_sort.cuh>
#include <cub/iterator/counting_input_iterator.cuh>
#include <algorithm>
#include <stdint.h>
#include <stdio.h>
#include <vector>

struct Keep {
  const bool *drop;
  __host__ __device__ bool operator()(const int64_t i) const { return !drop[i]; }
};

template <typename T> static T *upload(const T *h, int n) {
  T *d;
  cudaMalloc((void **)&d, n * sizeof(T));
  cudaMemcpy(d, h, n * sizeof(T), cudaMemcpyHostToDevice);
  return d;
}
template <typename T> static bool same(const T *d, const std::vector<T> &want) {
  std::vector<T> h(want.size());
  cudaMemcpy(h.data(), d, want.size() * sizeof(T), cudaMemcpyDeviceToHost);
  return h == want;
}
template <typename F> static bool run(F f) {
  size_t bytes = 0;
  void *tmp;
  if (f(nullptr, bytes) != cudaSuccess) return false;
  cudaMalloc(&tmp, bytes);
  const bool ok = f(tmp, bytes) == cudaSuccess;
  cudaFree(tmp);
  return ok;
}

int main() {
  int bad = 0;
  for (int n : {1, 257, 4096, 70001}) {
    std::vector<uint32_t> a(n), sum(n), idx(n), keys(n);
    std::vector<int64_t> l(n), before(n), kept, dropped;
    bool *drop = new bool[n];
    uint32_t x = 1, s = 0;
    int64_t t = 0;
    for (int i = 0; i < n; i++) {
      x = x * 1664525u + 1013904223u;
      a[i] = x >> 8; l[i] = (int64_t)x << 7; drop[i] = (x >> 20) % 3 == 0; idx[i] = i;
      s += a[i]; sum[i] = s;
      before[i] = t; t += l[i];
      (drop[i] ? dropped : kept).push_back(i);
    }
    uint32_t *da = upload(a.data(), n), *dk = upload(a.data(), n), *di = upload(idx.data(), n), *dv = upload(idx.data(), n);
    int64_t *dl = upload(l.data(), n), *dn = upload(l.data(), n), *dc = upload(l.data(), 1);
    bool *dd = upload(drop, n);
    bad += !run([&](void *p, size_t &b) { return cub::DeviceRadixSort::SortPairs(p, b, da, dk, di, dv, n, 2, 23); });
    std::stable_sort(idx.begin(), idx.end(), [&](uint32_t p, uint32_t q) { return (a[p] >> 2 & 0x1fffff) < (a[q] >> 2 & 0x1fffff); });
    for (int i = 0; i < n; i++) keys[i] = a[idx[i]];
    bad += !same(dk, keys) + !same(dv, idx);
    bad += !run([&](void *p, size_t &b) { return cub::DeviceScan::InclusiveSum(p, b, da, da, n); }) + !same(da, sum);
    bad += !run([&](void *p, size_t &b) { return cub::DeviceScan::ExclusiveSum(p, b, dl, dn, n); }) + !same(dn, before);
    const cub::CountingInputIterator<int64_t> from(0);
    bad += !run([&](void *p, size_t &b) { return cub::DeviceSelect::If(p, b, from, dn, dc, n, Keep{dd}); });
    bad += !same(dn, kept) + !same(dc, std::vector<int64_t>{(int64_t)kept.size()});
    bad += !run([&](void *p, size_t &b) { return cub::DeviceSelect::Flagged(p, b, from, dd, dn, dc, n); });
    bad += !same(dn, dropped) + !same(dc, std::vector<int64_t>{(int64_t)dropped.size()});
    delete[] drop;
  }
  printf("cub device int: %s, %d mismatches\n", cudaGetErrorString(cudaGetLastError()), bad);
  return bad != 0;
}
