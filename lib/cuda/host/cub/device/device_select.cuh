// DeviceSelect::Flagged and DeviceSelect::If over the indices of a CountingInputIterator, the input whose predicate can be
// evaluated without knowing its type. Unlike the other shims, cuda-rewrite inlines this file: the predicate of If is the
// program's own type, so the kernel that evaluates it is compiled in the program's device unit. The selection itself is
// __nfcxx_cub_select_index (lib/cuda/cub/device.cu).
#pragma once
#include <cub/cub.cuh>

template <typename T, typename Predicate>
__global__ void __nfcxx_cub_select_flags(const T first, const long long n, const Predicate predicate, unsigned char *flags) {
  const long long i = (long long)blockIdx.x * blockDim.x + threadIdx.x;
  if (i < n) flags[i] = predicate((T)(first + i)) ? 1 : 0;
}

namespace cub {
struct DeviceSelect {
  // bool or 1-byte flags; count is one item of device memory
  template <typename T, typename Flag, typename Count>
  static cudaError_t Flagged(void *tmp, size_t &bytes, CountingInputIterator<T> in, Flag *flags, T *out, Count *count,
                             long long n, cudaStream_t stream = 0) {
    static_assert(sizeof(T) == 8 && sizeof(Count) == 8 && sizeof(Flag) == 1, "cub::DeviceSelect::Flagged: these types are not lowered");
    return __nfcxx_cub_select_index(tmp, &bytes, (long long)*in, (const unsigned char *)flags, (long long *)out,
                                    (long long *)count, n, stream);
  }
  template <typename T, typename Count, typename Predicate>
  static cudaError_t If(void *tmp, size_t &bytes, CountingInputIterator<T> in, T *out, Count *count, long long n,
                        Predicate predicate, cudaStream_t stream = 0) {
    static_assert(sizeof(T) == 8 && sizeof(Count) == 8, "cub::DeviceSelect::If: these types are not lowered");
    // the flags follow the selection's own storage
    size_t own = 0;
    cudaError_t err = __nfcxx_cub_select_index(nullptr, &own, 0, nullptr, nullptr, nullptr, n, stream);
    if (err != cudaSuccess) return err;
    const size_t need = own + (size_t)(n > 0 ? n : 1);
    if (tmp == nullptr) {
      bytes = need;
      return cudaSuccess;
    }
    if (bytes < need) return cudaErrorInvalidValue;
    unsigned char *flags = (unsigned char *)tmp + own;
    if (n > 0) {
      void (*kernel)(const T, const long long, const Predicate, unsigned char *) = __nfcxx_cub_select_flags<T, Predicate>;
      kernel<<<(unsigned)((n + 255) / 256), 256, 0, stream>>>(*in, n, predicate, flags);
      err = cudaGetLastError();
      if (err != cudaSuccess) return err;
    }
    return __nfcxx_cub_select_index(tmp, &own, (long long)*in, flags, (long long *)out, (long long *)count, n, stream);
  }
};
}  // namespace cub
