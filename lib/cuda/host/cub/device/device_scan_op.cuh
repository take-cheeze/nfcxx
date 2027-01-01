// DeviceScan::ExclusiveScan with the program's own operator (any associative one; it need not commute). Like
// device_select.cuh, cuda-rewrite inlines this file, so that the kernels that call the operator are compiled in the
// program's device unit; it does so by itself, after <cub/cub.cuh>, in a unit that names ExclusiveScan.
//
// Each thread folds a chunk of 256 items in order; the chunks' values are scanned the same way, level by level, until 256
// or fewer are left, which one thread scans. Then each level's threads write their chunk from the prefix in front of it.
#pragma once
#include <cub/cub.cuh>

template <typename T, typename Op>
__global__ void __nfcxx_cub_scan_op_fold(const T *in, T *part, const long long n, const Op op) {
  const long long first = ((long long)blockIdx.x * blockDim.x + threadIdx.x) * 256;
  if (first >= n) return;
  const long long end = first + 256 < n ? first + 256 : n;
  T acc = in[first];
  for (long long i = first + 1; i < end; i++) acc = op(acc, in[i]);
  part[((long long)blockIdx.x * blockDim.x + threadIdx.x)] = acc;
}

// before[c] is the scan's value in front of chunk c. in and out may be the same array.
template <typename T, typename Op>
__global__ void __nfcxx_cub_scan_op_spread(const T *in, T *out, const T *before, const long long n, const Op op) {
  const long long chunk = (long long)blockIdx.x * blockDim.x + threadIdx.x, first = chunk * 256;
  if (first >= n) return;
  const long long end = first + 256 < n ? first + 256 : n;
  T acc = before[chunk];
  for (long long i = first; i < end; i++) {
    const T v = in[i];
    out[i] = acc;
    acc = op(acc, v);
  }
}

template <typename T, typename Op>
cudaError_t __nfcxx_cub_scan_op(void *tmp, size_t &bytes, const T *in, T *out, Op op, T init, long long n,
                                cudaStream_t stream) {
  // one item for the value in front of everything, then each level's chunk values and their prefixes
  size_t need = sizeof(T);
  for (long long m = n; m > 256;) {
    m = (m + 255) / 256;
    need += 2 * (size_t)m * sizeof(T);
  }
  if (tmp == nullptr) {
    bytes = need;
    return cudaSuccess;
  }
  if (bytes < need) return cudaErrorInvalidValue;
  if (n <= 0) return cudaSuccess;
  void (*fold)(const T *, T *, const long long, const Op) = __nfcxx_cub_scan_op_fold<T, Op>;
  void (*spread)(const T *, T *, const T *, const long long, const Op) = __nfcxx_cub_scan_op_spread<T, Op>;
  const T *src[9];
  T *dst[9];
  long long count[9];
  T *at = (T *)tmp;
  T *const top = at++;
  cudaError_t err = cudaMemcpyAsync(top, &init, sizeof(T), cudaMemcpyHostToDevice, stream);
  if (err != cudaSuccess) return err;
  int levels = 0;
  src[0] = in;
  dst[0] = out;
  count[0] = n;
  while (count[levels] > 256) {
    const long long m = (count[levels] + 255) / 256;
    T *const part = at, *const before = at + m;
    at += 2 * m;
    fold<<<(unsigned)((m + 255) / 256), 256, 0, stream>>>(src[levels], part, count[levels], op);
    err = cudaGetLastError();
    if (err != cudaSuccess) return err;
    levels++;
    src[levels] = part;
    dst[levels] = before;
    count[levels] = m;
  }
  for (int k = levels; k >= 0; k--) {
    const long long m = (count[k] + 255) / 256;
    spread<<<(unsigned)((m + 255) / 256), 256, 0, stream>>>(src[k], dst[k], k == levels ? top : dst[k + 1], count[k], op);
    err = cudaGetLastError();
    if (err != cudaSuccess) return err;
  }
  return cudaSuccess;
}

// What cub.cuh's DeviceScan::ExclusiveScan calls. The call below is qualified on purpose: cuda-rewrite reads the unit's
// text, where the types of T and Op never appear, and a qualified call of the function that launches tells it that the
// unit instantiates the kernels with arguments it cannot read. Their instances then come from the host object's symbols.
template <typename T, typename Op>
inline cudaError_t __nfcxx_cub_exclusive_scan(void *tmp, size_t &bytes, const T *in, T *out, Op op, T init, long long n,
                                              cudaStream_t stream) {
  return ::__nfcxx_cub_scan_op(tmp, bytes, in, out, op, init, n, stream);
}
