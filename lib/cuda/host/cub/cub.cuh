// Host shim for CUB's umbrella header, found before CUDA's own cub/cub.cuh on the host copy's include path (the
// driver adds lib/cuda/host first). CUB 13's headers do not parse in the host front end (CCCL's get_sreg_laneid and
// inline asm constraints), and the host copy never runs device code, so the classes the device unit lowers
// (CUB_DEF in tools/cuda-rewrite/cuda_rewrite.cpp) are declared here with host bodies that return their input.
// The device-wide algorithms ggml-cuda calls are overloads for its types, forwarding to lib/cuda/cub/device.cu (built
// by scripts/cuda-cub.rb and linked with -lcudart). The others are declared only, so a call of one fails at link time.
#pragma once
#include <stddef.h>
#include <type_traits>

#include <cuda_runtime.h>
#include <cuda_bf16.h>

namespace cub {
enum BlockLoadAlgorithm { BLOCK_LOAD_DIRECT, BLOCK_LOAD_WARP_TRANSPOSE };
enum BlockStoreAlgorithm { BLOCK_STORE_DIRECT, BLOCK_STORE_WARP_TRANSPOSE };

template <typename T, int BLOCK_THREADS, int ITEMS_PER_THREAD, BlockLoadAlgorithm ALGORITHM = BLOCK_LOAD_DIRECT>
class BlockLoad {
public:
  struct TempStorage { int unused; };
  BlockLoad(TempStorage &) {}
  void Load(const T *, T (&)[ITEMS_PER_THREAD]) const {}
};

template <typename T, int BLOCK_THREADS, int ITEMS_PER_THREAD, BlockStoreAlgorithm ALGORITHM = BLOCK_STORE_DIRECT>
class BlockStore {
public:
  struct TempStorage { int unused; };
  BlockStore(TempStorage &) {}
  void Store(T *, const T (&)[ITEMS_PER_THREAD]) const {}
};

enum BlockScanAlgorithm { BLOCK_SCAN_RAKING, BLOCK_SCAN_RAKING_MEMOIZE, BLOCK_SCAN_WARP_SCANS };
enum BlockReduceAlgorithm { BLOCK_REDUCE_RAKING, BLOCK_REDUCE_WARP_REDUCTIONS };
struct Sum { template <typename T> T operator()(const T &a, const T &b) const { return a + b; } };
struct Max { template <typename T> T operator()(const T &a, const T &b) const { return a < b ? b : a; } };
struct Min { template <typename T> T operator()(const T &a, const T &b) const { return b < a ? b : a; } };

template <typename T, int DIM_X, BlockScanAlgorithm ALGORITHM = BLOCK_SCAN_RAKING, int DIM_Y = 1, int DIM_Z = 1>
class BlockScan {
public:
  struct TempStorage { T unused[DIM_X * DIM_Y * DIM_Z / 32]; };
  BlockScan(TempStorage &) {}
  void InclusiveSum(T input, T &output) const { output = input; }
  void InclusiveSum(T input, T &output, T &block_aggregate) const {
    output = input;
    block_aggregate = input;
  }
  template <typename V> void ExclusiveSum(const V &, V &) const {}
  template <typename V> void ExclusiveSum(const V &, V &, T &) const {}
};

template <typename T, int DIM_X, BlockReduceAlgorithm ALGORITHM = BLOCK_REDUCE_RAKING, int DIM_Y = 1, int DIM_Z = 1>
class BlockReduce {
public:
  struct TempStorage { T unused[DIM_X * DIM_Y * DIM_Z / 32]; };
  BlockReduce(TempStorage &) {}
  template <typename Op> T Reduce(T input, Op) const { return input; }
  T Sum(T input) const { return input; }
};

// lib/cuda/cub/device.cu: nseg = 0 sorts one segment of n items; otherwise segment s is [begin[s], end[s]).
extern "C" cudaError_t __nfcxx_cub_reduce_sum_f32(void *, size_t *, const float *, float *, long long, cudaStream_t);
extern "C" cudaError_t __nfcxx_cub_scan_sum_f32(void *, size_t *, const float *, float *, long long, cudaStream_t);
extern "C" cudaError_t __nfcxx_cub_scan_sum_bf16(void *, size_t *, const unsigned short *, unsigned short *, long long,
                                                 cudaStream_t);
extern "C" cudaError_t __nfcxx_cub_sort_pairs_f32_i32(void *, size_t *, const float *, float *, const int *, int *,
                                                      long long, int, const int *, const int *, int, cudaStream_t);

extern "C" cudaError_t __nfcxx_cub_scan_sum_u32(void *, size_t *, const unsigned *, unsigned *, long long, int, cudaStream_t);
extern "C" cudaError_t __nfcxx_cub_scan_sum_u64(void *, size_t *, const unsigned long long *, unsigned long long *, long long,
                                                int, cudaStream_t);
extern "C" cudaError_t __nfcxx_cub_select_index(void *, size_t *, long long, const unsigned char *, long long *, long long *,
                                                long long, cudaStream_t);
extern "C" cudaError_t __nfcxx_cub_radix_sort_u32(void *, size_t *, const unsigned *, unsigned *, const unsigned *,
                                                  unsigned *, long long, int, int, int, cudaStream_t);
extern "C" cudaError_t __nfcxx_cub_radix_sort_u64(void *, size_t *, const unsigned long long *, unsigned long long *,
                                                  const unsigned *, unsigned *, long long, int, int, int, cudaStream_t);
extern "C" cudaError_t __nfcxx_cub_reduce_sum_u32(void *, size_t *, const unsigned *, unsigned *, long long, cudaStream_t);
extern "C" cudaError_t __nfcxx_cub_reduce_sum_u64(void *, size_t *, const unsigned long long *, unsigned long long *,
                                                  long long, cudaStream_t);

// Unsigned keys of 4 or 8 bytes: the integer radix sorts take these.
template <typename K> inline constexpr bool __nfcxx_unsigned_key = K(0) < K(-1) && K(1) / K(2) == K(0) && (sizeof(K) == 4 || sizeof(K) == 8);

// order: 1 for descending, and 2 for pairs (a call that asks for the size may name no arrays).
template <typename K>
inline cudaError_t __nfcxx_radix_sort(void *tmp, size_t &bytes, const K *kin, K *kout, const void *vin, void *vout,
                                      long long n, int begin_bit, int end_bit, int order, cudaStream_t stream) {
  if constexpr (sizeof(K) == 4)
    return __nfcxx_cub_radix_sort_u32(tmp, &bytes, (const unsigned *)kin, (unsigned *)kout, (const unsigned *)vin,
                                      (unsigned *)vout, n, begin_bit, end_bit, order, stream);
  else
    return __nfcxx_cub_radix_sort_u64(tmp, &bytes, (const unsigned long long *)kin, (unsigned long long *)kout,
                                      (const unsigned *)vin, (unsigned *)vout, n, begin_bit, end_bit, order, stream);
}

// The sum of a 4- or 8-byte integer type wraps the same signed or not. Another type fails to compile.
template <typename T>
inline cudaError_t __nfcxx_scan_integers(void *tmp, size_t &bytes, const T *in, T *out, long long n, int inclusive,
                                         cudaStream_t stream) {
  static_assert(T(1) / T(2) == T(0) && (sizeof(T) == 4 || sizeof(T) == 8), "cub::DeviceScan: this type is not lowered");
  if constexpr (sizeof(T) == 4) return __nfcxx_cub_scan_sum_u32(tmp, &bytes, (const unsigned *)in, (unsigned *)out, n, inclusive, stream);
  else return __nfcxx_cub_scan_sum_u64(tmp, &bytes, (const unsigned long long *)in, (unsigned long long *)out, n, inclusive, stream);
}

}  // namespace cub
template <typename T, typename Op>
cudaError_t __nfcxx_cub_exclusive_scan(void *tmp, size_t &bytes, const T *in, T *out, Op op, T init, long long n, cudaStream_t stream);
namespace cub {

template <typename T> class CountingInputIterator {
  T at_;
public:
  explicit CountingInputIterator(T at) : at_(at) {}
  T operator*() const { return at_; }
  T operator[](long long k) const { return (T)(at_ + k); }
};

// CUB's argument order: temporary storage and its size, then the data, then the counts, then the stream.
struct DeviceReduce {
  static cudaError_t Sum(void *tmp, size_t &bytes, const float *in, float *out, long long n, cudaStream_t stream = 0) {
    return __nfcxx_cub_reduce_sum_f32(tmp, &bytes, in, out, n, stream);
  }
  // 4- and 8-byte integers.
  template <typename T, std::enable_if_t<std::is_integral_v<T> && (sizeof(T) == 4 || sizeof(T) == 8), int> = 0>
  static cudaError_t Sum(void *tmp, size_t &bytes, const T *in, T *out, long long n, cudaStream_t stream = 0) {
    if constexpr (sizeof(T) == 4)
      return __nfcxx_cub_reduce_sum_u32(tmp, &bytes, (const unsigned *)in, (unsigned *)out, n, stream);
    else
      return __nfcxx_cub_reduce_sum_u64(tmp, &bytes, (const unsigned long long *)in, (unsigned long long *)out, n, stream);
  }
};
struct DeviceScan {
  static cudaError_t InclusiveSum(void *tmp, size_t &bytes, const float *in, float *out, long long n,
                                  cudaStream_t stream = 0) {
    return __nfcxx_cub_scan_sum_f32(tmp, &bytes, in, out, n, stream);
  }
  static cudaError_t InclusiveSum(void *tmp, size_t &bytes, const __nv_bfloat16 *in, __nv_bfloat16 *out, long long n,
                                  cudaStream_t stream = 0) {
    return __nfcxx_cub_scan_sum_bf16(tmp, &bytes, (const unsigned short *)in, (unsigned short *)out, n, stream);
  }
  // 4- and 8-byte integers. in and out may be the same array.
  template <typename T>
  static cudaError_t InclusiveSum(void *tmp, size_t &bytes, const T *in, T *out, long long n, cudaStream_t stream = 0) {
    return __nfcxx_scan_integers(tmp, bytes, in, out, n, 1, stream);
  }
  template <typename T>
  static cudaError_t ExclusiveSum(void *tmp, size_t &bytes, const T *in, T *out, long long n, cudaStream_t stream = 0) {
    return __nfcxx_scan_integers(tmp, bytes, in, out, n, 0, stream);
  }
  // The program's own associative operator: cub/device/device_scan_op.cuh, compiled in the program's unit.
  template <typename T, typename Op, typename Init>
  static cudaError_t ExclusiveScan(void *tmp, size_t &bytes, const T *in, T *out, Op op, Init init, long long n,
                                   cudaStream_t stream = 0) {
    return __nfcxx_cub_exclusive_scan(tmp, bytes, in, out, op, (T)init, n, stream);
  }
};
// The radix sorts take a bit range; ggml-cuda sorts on all 32 bits of a float key, the only range of float keys
// implemented. Unsigned keys of 4 or 8 bytes take any range, alone or with 4-byte values.
struct DeviceRadixSort {
  template <typename K, typename V, std::enable_if_t<__nfcxx_unsigned_key<K> && sizeof(V) == 4, int> = 0>
  static cudaError_t SortPairs(void *tmp, size_t &bytes, const K *kin, K *kout, const V *vin, V *vout, long long n,
                               int begin_bit = 0, int end_bit = sizeof(K) * 8, cudaStream_t stream = 0) {
    return __nfcxx_radix_sort(tmp, bytes, kin, kout, vin, vout, n, begin_bit, end_bit, 2, stream);
  }
  template <typename K, typename V, std::enable_if_t<__nfcxx_unsigned_key<K> && sizeof(V) == 4, int> = 0>
  static cudaError_t SortPairsDescending(void *tmp, size_t &bytes, const K *kin, K *kout, const V *vin, V *vout,
                                         long long n, int begin_bit = 0, int end_bit = sizeof(K) * 8,
                                         cudaStream_t stream = 0) {
    return __nfcxx_radix_sort(tmp, bytes, kin, kout, vin, vout, n, begin_bit, end_bit, 3, stream);
  }
  template <typename K, std::enable_if_t<__nfcxx_unsigned_key<K>, int> = 0>
  static cudaError_t SortKeys(void *tmp, size_t &bytes, const K *kin, K *kout, long long n, int begin_bit = 0,
                              int end_bit = sizeof(K) * 8, cudaStream_t stream = 0) {
    return __nfcxx_radix_sort(tmp, bytes, kin, kout, nullptr, nullptr, n, begin_bit, end_bit, 0, stream);
  }
  template <typename K, std::enable_if_t<__nfcxx_unsigned_key<K>, int> = 0>
  static cudaError_t SortKeysDescending(void *tmp, size_t &bytes, const K *kin, K *kout, long long n, int begin_bit = 0,
                                        int end_bit = sizeof(K) * 8, cudaStream_t stream = 0) {
    return __nfcxx_radix_sort(tmp, bytes, kin, kout, nullptr, nullptr, n, begin_bit, end_bit, 1, stream);
  }
  static cudaError_t SortPairs(void *tmp, size_t &bytes, const float *kin, float *kout, const int *vin, int *vout,
                               long long n, int begin_bit = 0, int end_bit = 32, cudaStream_t stream = 0) {
    if (begin_bit != 0 || end_bit != 32) return cudaErrorNotSupported;
    return __nfcxx_cub_sort_pairs_f32_i32(tmp, &bytes, kin, kout, vin, vout, n, 0, nullptr, nullptr, 0, stream);
  }
  static cudaError_t SortPairsDescending(void *tmp, size_t &bytes, const float *kin, float *kout, const int *vin,
                                         int *vout, long long n, int begin_bit = 0, int end_bit = 32,
                                         cudaStream_t stream = 0) {
    if (begin_bit != 0 || end_bit != 32) return cudaErrorNotSupported;
    return __nfcxx_cub_sort_pairs_f32_i32(tmp, &bytes, kin, kout, vin, vout, n, 0, nullptr, nullptr, 1, stream);
  }
};
struct DeviceSegmentedRadixSort {
  static cudaError_t SortPairs(void *tmp, size_t &bytes, const float *kin, float *kout, const int *vin, int *vout,
                               long long n, int nseg, const int *begin, const int *end, int begin_bit = 0,
                               int end_bit = 32, cudaStream_t stream = 0) {
    if (begin_bit != 0 || end_bit != 32) return cudaErrorNotSupported;
    return __nfcxx_cub_sort_pairs_f32_i32(tmp, &bytes, kin, kout, vin, vout, n, nseg, begin, end, 0, stream);
  }
  static cudaError_t SortPairsDescending(void *tmp, size_t &bytes, const float *kin, float *kout, const int *vin,
                                         int *vout, long long n, int nseg, const int *begin, const int *end,
                                         int begin_bit = 0, int end_bit = 32, cudaStream_t stream = 0) {
    if (begin_bit != 0 || end_bit != 32) return cudaErrorNotSupported;
    return __nfcxx_cub_sort_pairs_f32_i32(tmp, &bytes, kin, kout, vin, vout, n, nseg, begin, end, 1, stream);
  }
};
struct DeviceSegmentedSort {
  static cudaError_t SortPairs(void *tmp, size_t &bytes, const float *kin, float *kout, const int *vin, int *vout,
                               long long n, int nseg, const int *begin, const int *end, cudaStream_t stream = 0) {
    return __nfcxx_cub_sort_pairs_f32_i32(tmp, &bytes, kin, kout, vin, vout, n, nseg, begin, end, 0, stream);
  }
  static cudaError_t SortPairsDescending(void *tmp, size_t &bytes, const float *kin, float *kout, const int *vin,
                                         int *vout, long long n, int nseg, const int *begin, const int *end,
                                         cudaStream_t stream = 0) {
    return __nfcxx_cub_sort_pairs_f32_i32(tmp, &bytes, kin, kout, vin, vout, n, nseg, begin, end, 1, stream);
  }
};
// Not implemented: declared only, so a call fails at link time rather than computing nothing.
struct DeviceSegmentedScan {
  template <typename... Args> static cudaError_t InclusiveSegmentedSum(Args &&...);
};
struct DeviceTopK {
  template <typename... Args> static cudaError_t MaxPairs(Args &&...);
};
}  // namespace cub
