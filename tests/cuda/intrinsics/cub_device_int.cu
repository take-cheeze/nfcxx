// The integer device-wide CUB algorithms of lib/cuda/cub/device.cu: DeviceScan of 4- and 8-byte integers (in place too),
// DeviceReduce::Sum of integers, DeviceSelect::Flagged and ::If over a CountingInputIterator, and DeviceRadixSort's
// SortPairs and SortKeys, ascending and descending, of 4- and 8-byte unsigned keys, against the host.
#include <cuda_runtime.h>
#include <cub/device/device_scan.cuh>
#include <cub/device/device_select.cuh>
#include <cub/device/device_radix_sort.cuh>
#include <cub/device/device_reduce.cuh>
#include <functional>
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
    {  // a program may ask for the size without naming its arrays
      size_t named = 0, unnamed = 0;
      uint32_t *const none = nullptr;
      cub::DeviceRadixSort::SortPairs(nullptr, named, da, dk, di, dv, n, 2, 23);
      cub::DeviceRadixSort::SortPairs(nullptr, unnamed, none, none, none, none, n, 2, 23);
      bad += named != unnamed;
    }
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
    // the sum, keys alone, and descending order: 4- and 8-byte keys with many duplicates
    std::vector<uint32_t> d32(n), d32v(n), total(1, s ? 0 : 0);
    for (int i = 0; i < n; i++) total[0] += a[i];
    uint32_t *din = upload(a.data(), n), *dsum = upload(idx.data(), 1), *dout = upload(a.data(), n),
             *dvo = upload(a.data(), n), *dvi = upload(a.data(), n);
    bad += !run([&](void *p, size_t &b) { return cub::DeviceReduce::Sum(p, b, din, dsum, n); }) + !same(dsum, total);
    d32 = a;
    std::sort(d32.begin(), d32.end());
    bad += !run([&](void *p, size_t &b) { return cub::DeviceRadixSort::SortKeys(p, b, din, dout, n); }) + !same(dout, d32);
    std::sort(d32.begin(), d32.end(), std::greater<uint32_t>());
    bad += !run([&](void *p, size_t &b) { return cub::DeviceRadixSort::SortKeysDescending(p, b, din, dout, n); });
    bad += !same(dout, d32);
    std::vector<uint64_t> w(n), wk(n);
    for (int i = 0; i < n; i++) w[i] = (uint64_t)(a[i] % 7) << 40 | a[i] % 5;
    for (int i = 0; i < n; i++) d32v[i] = i;
    cudaMemcpy(dvi, d32v.data(), n * sizeof(uint32_t), cudaMemcpyHostToDevice);
    uint64_t *win = upload(w.data(), n), *wout = upload(w.data(), n);
    std::stable_sort(d32v.begin(), d32v.end(), [&](uint32_t p, uint32_t q) { return w[p] > w[q]; });
    for (int i = 0; i < n; i++) wk[i] = w[d32v[i]];
    bad += !run([&](void *p, size_t &b) { return cub::DeviceRadixSort::SortPairsDescending(p, b, win, wout, dvi, dvo, n); });
    bad += !same(wout, wk) + !same(dvo, d32v);
    delete[] drop;
  }
  printf("cub device int: %s, %d mismatches\n", cudaGetErrorString(cudaGetLastError()), bad);
  return bad != 0;
}
