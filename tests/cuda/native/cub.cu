// The device-wide CUB algorithms on integers (lib/cuda/cub/device.cu) against the host: a radix sort of pairs on a range of bits,
// sums in place and beside, and a selection by flags. tests/cuda/cpu/run.sh and tests/cuda/hexagon/run.sh run it with the
// compiled kernels and with the ones written by hand (lib/cuda/cpu/native/cub.c), which have to give the same.
#include <cuda_runtime.h>
#include <cub/device/device_scan.cuh>
#include <cub/device/device_select.cuh>
#include <cub/device/device_radix_sort.cuh>
#include <cub/iterator/counting_input_iterator.cuh>
#include <algorithm>
#include <stdint.h>
#include <stdio.h>
#include <vector>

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
  int n_devices = 0;
  if (cudaGetDeviceCount(&n_devices) != cudaSuccess || n_devices == 0) return 77;
  int bad = 0;
  for (int n : {1, 257, 4096, 4097, 70001}) {
    std::vector<uint32_t> a(n), sum(n), before(n), idx(n), keys(n);
    std::vector<int64_t> dropped;
    bool *drop = new bool[n];
    uint32_t x = (uint32_t)n, s = 0;
    for (int i = 0; i < n; i++) {
      x = x * 1664525u + 1013904223u;
      a[i] = x >> 8; drop[i] = (x >> 20) % 3 == 0; idx[i] = i;
      before[i] = s; s += a[i]; sum[i] = s;
      if (drop[i]) dropped.push_back(i);
    }
    uint32_t *da = upload(a.data(), n), *db = upload(a.data(), n), *dk = upload(a.data(), n), *di = upload(idx.data(), n), *dv = upload(idx.data(), n);
    int64_t *dn, *dc;
    cudaMalloc((void **)&dn, n * sizeof(int64_t)); cudaMalloc((void **)&dc, sizeof(int64_t));
    bool *dd = upload(drop, n);
    bad += !run([&](void *p, size_t &b) { return cub::DeviceRadixSort::SortPairs(p, b, da, dk, di, dv, n, 2, 23); });
    std::stable_sort(idx.begin(), idx.end(), [&](uint32_t p, uint32_t q) { return (a[p] >> 2 & 0x1fffff) < (a[q] >> 2 & 0x1fffff); });
    for (int i = 0; i < n; i++) keys[i] = a[idx[i]];
    bad += !same(dk, keys) + !same(dv, idx);
    // descending (equal keys keep their order), and keys alone
    std::vector<uint32_t> down(n), sorted(a);
    for (int i = 0; i < n; i++) down[i] = i;
    bad += !run([&](void *p, size_t &b) { return cub::DeviceRadixSort::SortPairsDescending(p, b, da, dk, di, dv, n, 2, 23); });
    std::stable_sort(down.begin(), down.end(), [&](uint32_t p, uint32_t q) { return (a[p] >> 2 & 0x1fffff) > (a[q] >> 2 & 0x1fffff); });
    for (int i = 0; i < n; i++) keys[i] = a[down[i]];
    bad += !same(dk, keys) + !same(dv, down);
    bad += !run([&](void *p, size_t &b) { return cub::DeviceRadixSort::SortKeys(p, b, da, dk, n); });
    std::sort(sorted.begin(), sorted.end());
    bad += !same(dk, sorted);
    bad += !run([&](void *p, size_t &b) { return cub::DeviceScan::ExclusiveSum(p, b, da, db, n); }) + !same(db, before);
    bad += !run([&](void *p, size_t &b) { return cub::DeviceScan::InclusiveSum(p, b, da, da, n); }) + !same(da, sum);
    const cub::CountingInputIterator<int64_t> from(0);
    bad += !run([&](void *p, size_t &b) { return cub::DeviceSelect::Flagged(p, b, from, dd, dn, dc, n); });
    bad += !same(dn, dropped) + !same(dc, std::vector<int64_t>{(int64_t)dropped.size()});
    delete[] drop;
  }
  printf("cub: %s, %d mismatches\n", cudaGetErrorString(cudaGetLastError()), bad);
  return bad != 0;
}
