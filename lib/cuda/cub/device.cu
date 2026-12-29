// The device-wide CUB algorithms that ggml-cuda calls (sum.cu and mean.cu: DeviceReduce::Sum; cumsum.cu:
// DeviceScan::InclusiveSum; argsort.cu: DeviceRadixSort, DeviceSegmentedRadixSort and DeviceSegmentedSort SortPairs),
// built by the nfcxx driver itself (scripts/cuda-cub.rb) and linked into hosted links that name -lcudart. The host shim
// (lib/cuda/host/cub/cub.cuh) forwards its overloads to the C functions here. CUB's protocol is kept: a call with a
// null temporary storage only sets the size it needs; the second call does the work, on the given stream.
//
// The results are CUB's: the sum and the scan accumulate in float (the scan of bf16 rounds each output once), and the
// sorts are stable and order the keys as CUB's radix sort does (each float's bits mapped to an unsigned key, so
// -0 < +0 and NaNs sort past the infinities). Descending sorts invert the mapped key, so equal keys keep their order.
// Speed is not the aim there: the sum and the scan are one block, the sort is a bottom-up merge sort (log2(n) passes).
//
// The integer algorithms below (DeviceScan of 4- and 8-byte integers, DeviceSelect of indices, DeviceRadixSort of
// unsigned keys on a bit range) split the input over up to 1024 blocks: a reduction per block, a scan of the blocks'
// totals, then the output pass.
#include <cuda_runtime.h>
#include <cub/cub.cuh>
#include <stddef.h>

static const int kThreads = 1024;

static __global__ void cub_sum_f32(const float *in, float *out, long long n) {
  __shared__ float part[kThreads];
  float acc = 0.0f;
  for (long long i = threadIdx.x; i < n; i += kThreads) acc += in[i];
  part[threadIdx.x] = acc;
  __syncthreads();
  for (int w = kThreads / 2; w > 0; w >>= 1) {
    if ((int)threadIdx.x < w) part[threadIdx.x] += part[threadIdx.x + w];
    __syncthreads();
  }
  if (threadIdx.x == 0) out[0] = part[0];
}

// The bits of a float as a float (the device prelude has __float_as_uint but not this direction).
static __device__ float as_float(unsigned u) { return *(const float *)&u; }

static __device__ float bf16_to_float(unsigned short b) {
  return as_float((unsigned)b << 16);
}

static __device__ unsigned short float_to_bf16(float f) {
  unsigned x = __float_as_uint(f);
  if ((x & 0x7fffffffu) > 0x7f800000u) return 0x7fffu;
  x += 0x7fffu + ((x >> 16) & 1u);
  return (unsigned short)(x >> 16);
}

// One block walks the input in chunks of kThreads, with the running total of the chunks before (carry).
static __device__ float block_inclusive_scan(float v, float *buf) {
  buf[threadIdx.x] = v;
  __syncthreads();
  for (int off = 1; off < kThreads; off <<= 1) {
    float u = (int)threadIdx.x >= off ? buf[threadIdx.x - off] : 0.0f;
    __syncthreads();
    buf[threadIdx.x] += u;
    __syncthreads();
  }
  return buf[threadIdx.x];
}

static __global__ void cub_scan_f32(const float *in, float *out, long long n) {
  __shared__ float buf[kThreads];
  __shared__ float carry;
  if (threadIdx.x == 0) carry = 0.0f;
  __syncthreads();
  for (long long base = 0; base < n; base += kThreads) {
    const long long i = base + threadIdx.x;
    float s = block_inclusive_scan(i < n ? in[i] : 0.0f, buf);
    if (i < n) out[i] = s + carry;
    __syncthreads();
    if (threadIdx.x == kThreads - 1) carry += s;
    __syncthreads();
  }
}

static __global__ void cub_scan_bf16(const unsigned short *in, unsigned short *out, long long n) {
  __shared__ float buf[kThreads];
  __shared__ float carry;
  if (threadIdx.x == 0) carry = 0.0f;
  __syncthreads();
  for (long long base = 0; base < n; base += kThreads) {
    const long long i = base + threadIdx.x;
    float s = block_inclusive_scan(i < n ? bf16_to_float(in[i]) : 0.0f, buf);
    if (i < n) out[i] = float_to_bf16(s + carry);
    __syncthreads();
    if (threadIdx.x == kThreads - 1) carry += s;
    __syncthreads();
  }
}

// The radix order of a float: negative values have all their bits inverted, the others only the sign bit.
static __device__ unsigned key_of(float f, unsigned flip) {
  unsigned u = __float_as_uint(f);
  return (u ^ ((u & 0x80000000u) ? 0xffffffffu : 0x80000000u)) ^ flip;
}

static __device__ float float_of(unsigned k, unsigned flip) {
  k ^= flip;
  return as_float(k ^ ((k & 0x80000000u) ? 0x80000000u : 0xffffffffu));
}

static __global__ void cub_sort_init(const float *kin, const int *vin, unsigned *keys, int *vals, long long n, unsigned flip) {
  const long long i = (long long)blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  keys[i] = key_of(kin[i], flip);
  vals[i] = vin[i];
}

static __global__ void cub_sort_final(const unsigned *keys, const int *vals, float *kout, int *vout, long long n, unsigned flip) {
  const long long i = (long long)blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  kout[i] = float_of(keys[i], flip);
  vout[i] = vals[i];
}

// The segment of item i: [begin, end) of the last segment that begins at or before i, or i alone when no segment
// holds it (CUB leaves such items out; here they stay where they are).
static __device__ void segment_of(long long i, long long n, int nseg, const int *begin, const int *end, long long &b,
                           long long &e) {
  if (nseg == 0) {
    b = 0;
    e = n;
    return;
  }
  int lo = 0, hi = nseg;  // the first segment whose begin is past i
  while (lo < hi) {
    const int mid = (lo + hi) / 2;
    if (begin[mid] <= i) lo = mid + 1;
    else hi = mid;
  }
  if (lo == 0 || i >= end[lo - 1]) {
    b = i;
    e = i + 1;
    return;
  }
  b = begin[lo - 1];
  e = end[lo - 1];
}

// One merge pass of width w: runs of w items, pairwise merged. An item of the left run goes before the equal items of
// the right one (lower bound there), an item of the right run after the equal ones of the left (upper bound), so the
// merge is stable.
static __global__ void cub_sort_merge(const unsigned *keys, const int *vals, unsigned *okeys, int *ovals, long long n, int nseg,
                           const int *begin, const int *end, long long w) {
  const long long i = (long long)blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  long long sb, se;
  segment_of(i, n, nseg, begin, end, sb, se);
  const long long run = (i - sb) / w;
  const long long start = sb + run * w;
  const unsigned k = keys[i];
  long long pos;
  if (run % 2 == 0) {
    const long long ob = start + w < se ? start + w : se, oe = start + 2 * w < se ? start + 2 * w : se;
    long long lo = ob, hi = oe;
    while (lo < hi) {
      const long long mid = (lo + hi) / 2;
      if (keys[mid] < k) lo = mid + 1;
      else hi = mid;
    }
    pos = start + (i - start) + (lo - ob);
  } else {
    const long long ob = start - w, oe = start;
    long long lo = ob, hi = oe;
    while (lo < hi) {
      const long long mid = (lo + hi) / 2;
      if (keys[mid] <= k) lo = mid + 1;
      else hi = mid;
    }
    pos = ob + (i - start) + (lo - ob);
  }
  okeys[pos] = k;
  ovals[pos] = vals[i];
}

// ---- integers: reduce, scan the totals, write ------------------------------------------------------------------

static const int kTileThreads = 256;
static const int kMaxTiles = 1024;

// The items of a block: `tile` consecutive ones, a multiple of kTileThreads.
struct Tiles {
  int blocks;
  long long tile;
};
static Tiles tiles_for(long long n) {
  const long long least = kTileThreads * 16;
  long long blocks = (n + least - 1) / least;
  if (blocks > kMaxTiles) blocks = kMaxTiles;
  if (blocks < 1) blocks = 1;
  const long long chunks = (n + blocks * kTileThreads - 1) / (blocks * kTileThreads);
  return {(int)blocks, (chunks < 1 ? 1 : chunks) * kTileThreads};
}

// What an item adds to the sum: its value, or 1 for a flag that is set.
template <typename T> static __device__ T addend(T v) { return v; }
template <typename T> static __device__ T addend(unsigned char v) { return v != 0 ? T(1) : T(0); }

template <typename T, typename In>
static __global__ void cub_tile_sum(const In *in, T *totals, long long n, long long tile) {
  typedef cub::BlockReduce<T, kTileThreads> Reduce;
  __shared__ typename Reduce::TempStorage temp;
  const long long begin = blockIdx.x * tile, end = begin + tile < n ? begin + tile : n;
  T acc = T(0);
  for (long long i = begin + threadIdx.x; i < end; i += kTileThreads) acc += addend<T>(in[i]);
  acc = Reduce(temp).Sum(acc);
  if (threadIdx.x == 0) totals[blockIdx.x] = acc;
}

// One block: each total becomes the sum of the totals before it, and *sum (when given) the sum of all.
template <typename T>
static __global__ void cub_totals_scan(T *totals, int blocks, T *sum) {
  typedef cub::BlockScan<T, kMaxTiles> Scan;
  __shared__ typename Scan::TempStorage temp;
  const bool valid = (int)threadIdx.x < blocks;
  T before, all;
  Scan(temp).ExclusiveSum(valid ? totals[threadIdx.x] : T(0), before, all);
  if (valid) totals[threadIdx.x] = before;
  if (threadIdx.x == 0 && sum != nullptr) *sum = all;
}

// in and out may be the same array: each item is read and then written by one thread.
template <typename T>
static __global__ void cub_tile_scan(const T *in, T *out, const T *totals, long long n, long long tile, int inclusive) {
  typedef cub::BlockScan<T, kTileThreads> Scan;
  __shared__ typename Scan::TempStorage temp;
  const long long begin = blockIdx.x * tile, end = begin + tile < n ? begin + tile : n;
  T carry = totals[blockIdx.x];
  for (long long base = begin; base < end; base += kTileThreads) {
    const long long i = base + threadIdx.x;
    const T v = i < end ? in[i] : T(0);
    T s, all;
    Scan(temp).InclusiveSum(v, s, all);
    if (i < end) out[i] = carry + (inclusive ? s : s - v);
    carry += all;
  }
}

// out gets first + i for each item i whose flag is set, in order
static __global__ void cub_tile_select(const unsigned char *flags, long long first, long long *out, const long long *totals,
                                       long long n, long long tile) {
  typedef cub::BlockScan<unsigned, kTileThreads> Scan;
  __shared__ typename Scan::TempStorage temp;
  const long long begin = blockIdx.x * tile, end = begin + tile < n ? begin + tile : n;
  long long carry = totals[blockIdx.x];
  for (long long base = begin; base < end; base += kTileThreads) {
    const long long i = base + threadIdx.x;
    const bool set = i < end && flags[i] != 0;
    unsigned before, all;
    Scan(temp).ExclusiveSum(set ? 1u : 0u, before, all);
    if (set) out[carry + before] = first + i;
    carry += all;
  }
}

// ---- radix sort: one pass per digit of up to 4 bits, stable ----------------------------------------------------

static const int kDigits = 16;

// counts[d * blocks + b]: the keys of block b with digit d
// (a key's digit is taken from key ^ flip: all ones for a descending sort, which stays stable)
template <typename K>
static __global__ void cub_radix_count(const K *keys, unsigned *counts, long long n, long long tile, int shift,
                                       unsigned mask, K flip) {
  __shared__ unsigned hist[kDigits];
  const long long begin = blockIdx.x * tile, end = begin + tile < n ? begin + tile : n;
  if (threadIdx.x < kDigits) hist[threadIdx.x] = 0u;
  __syncthreads();
  for (long long i = begin + threadIdx.x; i < end; i += kTileThreads) atomicAdd(&hist[(unsigned)((keys[i] ^ flip) >> shift) & mask], 1u);
  __syncthreads();
  if (threadIdx.x < kDigits) counts[(long long)threadIdx.x * gridDim.x + blockIdx.x] = hist[threadIdx.x];
}

// places: the scanned counts, so places[d * blocks + b] is where the first key of block b with digit d goes
// vals and ovals are null for a sort of keys alone
template <typename K>
static __global__ void cub_radix_scatter(const K *keys, const unsigned *vals, K *okeys, unsigned *ovals,
                                         const unsigned *places, long long n, long long tile, int shift, unsigned mask,
                                         K flip) {
  const int warps = kTileThreads / 32;
  __shared__ unsigned place[kDigits];
  __shared__ unsigned warp_count[kTileThreads / 32 * kDigits];
  const long long begin = blockIdx.x * tile, end = begin + tile < n ? begin + tile : n;
  const int tid = threadIdx.x, lane = tid & 31, warp = tid >> 5;
  if (tid < kDigits) place[tid] = places[(long long)tid * gridDim.x + blockIdx.x];
  for (long long base = begin; base < end; base += kTileThreads) {
    if (tid < warps * kDigits) warp_count[tid] = 0u;
    __syncthreads();
    const long long i = base + tid;
    const bool valid = i < end;
    const K key = valid ? keys[i] : K(0);
    const unsigned d = (unsigned)((key ^ flip) >> shift) & mask;
    unsigned same = __ballot_sync(0xffffffffu, valid);  // the lanes with this lane's digit
    for (int b = 0; b < 4; b++) {
      const unsigned ones = __ballot_sync(0xffffffffu, (d >> b) & 1u);
      same &= ((d >> b) & 1u) != 0u ? ones : ~ones;
    }
    const unsigned rank = __popc(same & ((1u << lane) - 1u));
    if (valid && rank == 0u) warp_count[warp * kDigits + d] = __popc(same);
    __syncthreads();
    if (valid) {
      unsigned at = place[d] + rank;
      for (int w = 0; w < warp; w++) at += warp_count[w * kDigits + d];
      okeys[at] = key;
      if (vals != nullptr) ovals[at] = vals[i];
    }
    __syncthreads();
    if (tid < kDigits) {
      unsigned all = 0u;
      for (int w = 0; w < warps; w++) all += warp_count[w * kDigits + tid];
      place[tid] += all;
    }
    __syncthreads();
  }
}

template <typename K>
static __global__ void cub_copy_pairs(const K *keys, const unsigned *vals, K *okeys, unsigned *ovals, long long n) {
  const long long i = (long long)blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  okeys[i] = keys[i];
  if (vals != nullptr) ovals[i] = vals[i];
}

static long long blocks_for(long long n) { return (n + 255) / 256; }

// totals: kMaxTiles items
template <typename T>
static cudaError_t scan_integers(T *totals, const T *in, T *out, long long n, int inclusive, cudaStream_t stream) {
  const Tiles t = tiles_for(n);
  void (*sum)(const T *, T *, long long, long long) = cub_tile_sum<T, T>;
  void (*scan)(T *, int, T *) = cub_totals_scan<T>;
  void (*write)(const T *, T *, const T *, long long, long long, int) = cub_tile_scan<T>;
  sum<<<t.blocks, kTileThreads, 0, stream>>>(in, totals, n, t.tile);
  scan<<<1, kMaxTiles, 0, stream>>>(totals, t.blocks, nullptr);
  write<<<t.blocks, kTileThreads, 0, stream>>>(in, out, totals, n, t.tile, inclusive);
  return cudaGetLastError();
}

template <typename T>
static cudaError_t scan_call(void *tmp, size_t *bytes, const T *in, T *out, long long n, int inclusive, cudaStream_t stream) {
  const size_t need = kMaxTiles * sizeof(T);
  if (tmp == nullptr) {
    *bytes = need;
    return cudaSuccess;
  }
  if (*bytes < need) return cudaErrorInvalidValue;
  if (n <= 0) return cudaSuccess;
  return scan_integers<T>((T *)tmp, in, out, n, inclusive, stream);
}

extern "C" cudaError_t __nfcxx_cub_scan_sum_u32(void *tmp, size_t *bytes, const unsigned *in, unsigned *out, long long n,
                                                int inclusive, cudaStream_t stream) {
  return scan_call<unsigned>(tmp, bytes, in, out, n, inclusive, stream);
}

extern "C" cudaError_t __nfcxx_cub_scan_sum_u64(void *tmp, size_t *bytes, const unsigned long long *in,
                                                unsigned long long *out, long long n, int inclusive, cudaStream_t stream) {
  return scan_call<unsigned long long>(tmp, bytes, in, out, n, inclusive, stream);
}

extern "C" cudaError_t __nfcxx_cub_select_index(void *tmp, size_t *bytes, long long first, const unsigned char *flags,
                                                long long *out, long long *count, long long n, cudaStream_t stream) {
  const size_t need = kMaxTiles * sizeof(long long);
  if (tmp == nullptr) {
    *bytes = need;
    return cudaSuccess;
  }
  if (*bytes < need) return cudaErrorInvalidValue;
  const Tiles t = tiles_for(n);
  long long *totals = (long long *)tmp;
  void (*sum)(const unsigned char *, long long *, long long, long long) = cub_tile_sum<long long, unsigned char>;
  void (*scan)(long long *, int, long long *) = cub_totals_scan<long long>;
  if (n > 0) sum<<<t.blocks, kTileThreads, 0, stream>>>(flags, totals, n, t.tile);
  scan<<<1, kMaxTiles, 0, stream>>>(totals, n > 0 ? t.blocks : 0, count);
  if (n > 0) cub_tile_select<<<t.blocks, kTileThreads, 0, stream>>>(flags, first, out, totals, n, t.tile);
  return cudaGetLastError();
}

// Bits [begin_bit, end_bit) of the keys order the items; items that are equal there keep their order. order is 1 for
// descending, and 2 for pairs: vin and vout are 4-byte values then (a call that asks for the size may name no arrays). The inputs are not written, and do not overlap the outputs. n is below 2^32
// (the places are 32 bits).
template <typename K>
static cudaError_t radix_sort(void *tmp, size_t *bytes, const K *kin, K *kout, const unsigned *vin, unsigned *vout,
                              long long n, int begin_bit, int end_bit, int order, cudaStream_t stream) {
  if (begin_bit < 0 || end_bit > (int)sizeof(K) * 8 || begin_bit > end_bit || n >= (1ll << 32)) return cudaErrorInvalidValue;
  const bool pairs = (order & 2) != 0, descending = (order & 1) != 0;
  const Tiles t = tiles_for(n);
  const size_t items = (size_t)(n > 0 ? n : 1), counts_n = (size_t)t.blocks * kDigits;
  // the keys first (the widest alignment), then the values, the counts and their totals
  const size_t need = items * sizeof(K) + ((pairs ? items : 0) + counts_n + kMaxTiles) * sizeof(unsigned);
  if (tmp == nullptr) {
    *bytes = need;
    return cudaSuccess;
  }
  if (*bytes < need) return cudaErrorInvalidValue;
  if (n <= 0) return cudaSuccess;
  K *kt = (K *)tmp;
  unsigned *vt = (unsigned *)(kt + items), *counts = vt + (pairs ? items : 0), *totals = counts + counts_n;
  if (!pairs) vt = nullptr;
  const K flip = descending ? (K)~K(0) : K(0);
  const int passes = (end_bit - begin_bit + 3) / 4;
  void (*copy)(const K *, const unsigned *, K *, unsigned *, long long) = cub_copy_pairs<K>;
  void (*count)(const K *, unsigned *, long long, long long, int, unsigned, K) = cub_radix_count<K>;
  void (*scatter)(const K *, const unsigned *, K *, unsigned *, const unsigned *, long long, long long, int, unsigned, K) =
      cub_radix_scatter<K>;
  if (passes == 0) copy<<<(unsigned)blocks_for(n), 256, 0, stream>>>(kin, vin, kout, vout, n);
  const K *ks = kin;
  const unsigned *vs = vin;
  for (int p = 0; p < passes; p++) {
    // the last pass writes the output, the ones before it take turns
    const bool to_out = (passes - p) % 2 == 1;
    K *kd = to_out ? kout : kt;
    unsigned *vd = to_out ? vout : vt;
    const int shift = begin_bit + 4 * p;
    const unsigned mask = end_bit - shift >= 4 ? 15u : (1u << (end_bit - shift)) - 1u;
    count<<<t.blocks, kTileThreads, 0, stream>>>(ks, counts, n, t.tile, shift, mask, flip);
    const cudaError_t err = scan_integers<unsigned>(totals, counts, counts, (long long)counts_n, 0, stream);
    if (err != cudaSuccess) return err;
    scatter<<<t.blocks, kTileThreads, 0, stream>>>(ks, vs, kd, vd, counts, n, t.tile, shift, mask, flip);
    ks = kd;
    vs = vd;
  }
  return cudaGetLastError();
}

extern "C" cudaError_t __nfcxx_cub_radix_sort_u32(void *tmp, size_t *bytes, const unsigned *kin, unsigned *kout,
                                                  const unsigned *vin, unsigned *vout, long long n, int begin_bit,
                                                  int end_bit, int order, cudaStream_t stream) {
  return radix_sort<unsigned>(tmp, bytes, kin, kout, vin, vout, n, begin_bit, end_bit, order, stream);
}

extern "C" cudaError_t __nfcxx_cub_radix_sort_u64(void *tmp, size_t *bytes, const unsigned long long *kin,
                                                  unsigned long long *kout, const unsigned *vin, unsigned *vout,
                                                  long long n, int begin_bit, int end_bit, int order,
                                                  cudaStream_t stream) {
  return radix_sort<unsigned long long>(tmp, bytes, kin, kout, vin, vout, n, begin_bit, end_bit, order, stream);
}

// The sum of 4- or 8-byte integers: a total per block, then their sum.
template <typename T>
static cudaError_t reduce_integers(void *tmp, size_t *bytes, const T *in, T *out, long long n, cudaStream_t stream) {
  const size_t need = kMaxTiles * sizeof(T);
  if (tmp == nullptr) {
    *bytes = need;
    return cudaSuccess;
  }
  if (*bytes < need) return cudaErrorInvalidValue;
  const Tiles t = tiles_for(n);
  T *totals = (T *)tmp;
  void (*sum)(const T *, T *, long long, long long) = cub_tile_sum<T, T>;
  void (*scan)(T *, int, T *) = cub_totals_scan<T>;
  if (n > 0) sum<<<t.blocks, kTileThreads, 0, stream>>>(in, totals, n, t.tile);
  scan<<<1, kMaxTiles, 0, stream>>>(totals, n > 0 ? t.blocks : 0, out);
  return cudaGetLastError();
}

extern "C" cudaError_t __nfcxx_cub_reduce_sum_u32(void *tmp, size_t *bytes, const unsigned *in, unsigned *out,
                                                  long long n, cudaStream_t stream) {
  return reduce_integers<unsigned>(tmp, bytes, in, out, n, stream);
}

extern "C" cudaError_t __nfcxx_cub_reduce_sum_u64(void *tmp, size_t *bytes, const unsigned long long *in,
                                                  unsigned long long *out, long long n, cudaStream_t stream) {
  return reduce_integers<unsigned long long>(tmp, bytes, in, out, n, stream);
}

extern "C" cudaError_t __nfcxx_cub_reduce_sum_f32(void *tmp, size_t *bytes, const float *in, float *out, long long n,
                                                  cudaStream_t stream) {
  if (tmp == nullptr) {
    *bytes = 16;
    return cudaSuccess;
  }
  cub_sum_f32<<<1, kThreads, 0, stream>>>(in, out, n);
  return cudaGetLastError();
}

extern "C" cudaError_t __nfcxx_cub_scan_sum_f32(void *tmp, size_t *bytes, const float *in, float *out, long long n,
                                                cudaStream_t stream) {
  if (tmp == nullptr) {
    *bytes = 16;
    return cudaSuccess;
  }
  if (n > 0) cub_scan_f32<<<1, kThreads, 0, stream>>>(in, out, n);
  return cudaGetLastError();
}

extern "C" cudaError_t __nfcxx_cub_scan_sum_bf16(void *tmp, size_t *bytes, const unsigned short *in,
                                                 unsigned short *out, long long n, cudaStream_t stream) {
  if (tmp == nullptr) {
    *bytes = 16;
    return cudaSuccess;
  }
  if (n > 0) cub_scan_bf16<<<1, kThreads, 0, stream>>>(in, out, n);
  return cudaGetLastError();
}

// nseg = 0: one segment of n items. Otherwise segment s is [begin[s], end[s]) (device arrays, ascending).
extern "C" cudaError_t __nfcxx_cub_sort_pairs_f32_i32(void *tmp, size_t *bytes, const float *kin, float *kout,
                                                      const int *vin, int *vout, long long n, int nseg,
                                                      const int *begin, const int *end, int descending,
                                                      cudaStream_t stream) {
  const size_t need = (size_t)(n > 0 ? n : 1) * 16 + 256;
  if (tmp == nullptr) {
    *bytes = need;
    return cudaSuccess;
  }
  if (*bytes < need) return cudaErrorInvalidValue;
  if (n <= 0) return cudaSuccess;
  unsigned *ka = (unsigned *)tmp, *kb = ka + n;
  int *va = (int *)(kb + n), *vb = va + n;
  const unsigned flip = descending ? 0xffffffffu : 0u;
  const long long g = blocks_for(n);
  cub_sort_init<<<(unsigned)g, 256, 0, stream>>>(kin, vin, ka, va, n, flip);
  for (long long w = 1; w < n; w *= 2) {
    cub_sort_merge<<<(unsigned)g, 256, 0, stream>>>(ka, va, kb, vb, n, nseg, begin, end, w);
    unsigned *tk = ka; ka = kb; kb = tk;
    int *tv = va; va = vb; vb = tv;
  }
  cub_sort_final<<<(unsigned)g, 256, 0, stream>>>(ka, va, kout, vout, n, flip);
  return cudaGetLastError();
}
