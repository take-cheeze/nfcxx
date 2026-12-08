// HIP-side shims for CUDA names that HIP does not define, for the source that `nfcxx --emit-hip` writes (docs/notes/gpu.md,
// "CUDA source to HIP"). The emitted file is standalone, so the rewriter (tools/cuda-rewrite --hip) copies this header into
// its output after the HIP includes. It is not included by lib/hip/cuda_runtime.h: the AMD path of the nfcxx driver gets its
// device intrinsics from the rewriter's device prelude, and this header would define them twice.
//
// Each shim keeps CUDA's signature. The runtime shims call the HIP function with HIP's arguments and return what HIP returns.
#ifndef NFCXX_HIP_SHIMS_H
#define NFCXX_HIP_SHIMS_H

#include <hip/hip_runtime.h>
#include <hip/hip_fp16.h>
#include <hip/hip_bf16.h>

// The bfloat16 types under their CUDA names (cuda_bf16.h): HIP's are __hip_bfloat16 and __hip_bfloat162.
typedef __hip_bfloat16 __nv_bfloat16;
typedef __hip_bfloat162 __nv_bfloat162;
typedef __hip_bfloat162 nv_bfloat162;

// The integer SIMD intrinsics (four bytes in a 32-bit word), as CUDA's definitions.
static inline __host__ __device__ int __dp4a(int a, int b, int c) {
  for (int k = 0; k < 4; k++) {
    int x = (signed char)((unsigned int)a >> (8 * k)), y = (signed char)((unsigned int)b >> (8 * k));
    c += x * y;
  }
  return c;
}
static inline __host__ __device__ unsigned int __vsub4(unsigned int a, unsigned int b) {
  unsigned int s = (a ^ ~b) & 0x80808080u;
  unsigned int r = (a | 0x80808080u) - (b & 0x7f7f7f7fu);
  return r ^ s;
}
static inline __host__ __device__ unsigned int __vcmpne4(unsigned int a, unsigned int b) {
  unsigned int x = a ^ b;     // a byte differs when any of its bits is set: fold each byte into its low bit
  x |= x >> 4;
  x |= x >> 2;
  x |= x >> 1;
  return (x & 0x01010101u) * 0xffu;
}

// The sleep: a hint of about the given time (the AMD sleep instruction counts 64-cycle units).
static inline __device__ void __nanosleep(unsigned int ns) {
  while (ns > 0) {
    __builtin_amdgcn_s_sleep(1);
    ns = ns > 64 ? ns - 64 : 0;
  }
}

static inline __device__ void __trap(void) { __builtin_trap(); }

// The double to half conversion rounds the double once, as CUDA's (the clang _Float16 conversion is that rounding).
static inline __host__ __device__ __half __double2half(double d) {
  _Float16 h = (_Float16)d;
  __half r;
  __builtin_memcpy(&r, &h, sizeof r);
  return r;
}

// The packed max of two __half2 (CUDA's __hmax2 for __half2, lane by lane).
static inline __host__ __device__ __half2 __hmax2(__half2 a, __half2 b) {
  __half2 r;
  r.x = __hmax(a.x, b.x);
  r.y = __hmax(a.y, b.y);
  return r;
}

// The warp functions of HIP take a 64-bit mask (its static_assert); CUDA's are 32-bit (unsigned). The unsigned
// overloads widen the mask and call HIP's, so CUDA's call with 0xffffffffu compiles. HIP's templates stay for 64-bit masks.
static inline __device__ void __syncwarp(unsigned int mask) { __syncwarp((unsigned long long)mask); }
static inline __device__ unsigned int __ballot_sync(unsigned int mask, int predicate) {
  return (unsigned int)__ballot_sync((unsigned long long)mask, predicate);
}
static inline __device__ int __all_sync(unsigned int mask, int predicate) {
  return __all_sync((unsigned long long)mask, predicate);
}
static inline __device__ int __any_sync(unsigned int mask, int predicate) {
  return __any_sync((unsigned long long)mask, predicate);
}
template <typename T>
static inline __device__ T __shfl_sync(unsigned int mask, T var, int srcLane, int width = warpSize) {
  return __shfl_sync((unsigned long long)mask, var, srcLane, width);
}
template <typename T>
static inline __device__ T __shfl_up_sync(unsigned int mask, T var, unsigned int delta, int width = warpSize) {
  return __shfl_up_sync((unsigned long long)mask, var, delta, width);
}
template <typename T>
static inline __device__ T __shfl_down_sync(unsigned int mask, T var, unsigned int delta, int width = warpSize) {
  return __shfl_down_sync((unsigned long long)mask, var, delta, width);
}
template <typename T>
static inline __device__ T __shfl_xor_sync(unsigned int mask, T var, int laneMask, int width = warpSize) {
  return __shfl_xor_sync((unsigned long long)mask, var, laneMask, width);
}

// The reductions take a 32-bit mask too (HIP has them for a 64-bit mask). Per type, since a template over the value would
// be ambiguous with HIP's: the int and unsigned ones (HIP's 64-bit element types are not declared on this HIP for all ops).


// The reductions take a 32-bit mask too (HIP has them for a 64-bit mask), for the int and unsigned element types.
static inline __device__ int __reduce_add_sync(unsigned int mask, int val) { return __reduce_add_sync<unsigned long long>((unsigned long long)mask, val); }
static inline __device__ unsigned int __reduce_add_sync(unsigned int mask, unsigned int val) { return __reduce_add_sync<unsigned long long>((unsigned long long)mask, val); }
static inline __device__ int __reduce_min_sync(unsigned int mask, int val) { return __reduce_min_sync<unsigned long long>((unsigned long long)mask, val); }
static inline __device__ unsigned int __reduce_min_sync(unsigned int mask, unsigned int val) { return __reduce_min_sync<unsigned long long>((unsigned long long)mask, val); }
static inline __device__ int __reduce_max_sync(unsigned int mask, int val) { return __reduce_max_sync<unsigned long long>((unsigned long long)mask, val); }
static inline __device__ unsigned int __reduce_max_sync(unsigned int mask, unsigned int val) { return __reduce_max_sync<unsigned long long>((unsigned long long)mask, val); }
static inline __device__ int __reduce_and_sync(unsigned int mask, int val) { return __reduce_and_sync<unsigned long long>((unsigned long long)mask, val); }
static inline __device__ unsigned int __reduce_and_sync(unsigned int mask, unsigned int val) { return __reduce_and_sync<unsigned long long>((unsigned long long)mask, val); }
static inline __device__ int __reduce_or_sync(unsigned int mask, int val) { return __reduce_or_sync<unsigned long long>((unsigned long long)mask, val); }
static inline __device__ unsigned int __reduce_or_sync(unsigned int mask, unsigned int val) { return __reduce_or_sync<unsigned long long>((unsigned long long)mask, val); }
static inline __device__ int __reduce_xor_sync(unsigned int mask, int val) { return __reduce_xor_sync<unsigned long long>((unsigned long long)mask, val); }
static inline __device__ unsigned int __reduce_xor_sync(unsigned int mask, unsigned int val) { return __reduce_xor_sync<unsigned long long>((unsigned long long)mask, val); }

// The CUDA runtime signatures that differ from HIP's: a kernel is named by its typed function pointer, and graphs
// are instantiated with flags (the HIP call takes the error node and the log buffer too).
template <typename F>
static inline hipError_t hipFuncGetAttributes(hipFuncAttributes *attr, F *func) {
  return hipFuncGetAttributes(attr, (const void *)func);
}
template <typename F>
static inline hipError_t hipFuncSetAttribute(F *func, hipFuncAttribute attr, int value) {
  return hipFuncSetAttribute((const void *)func, attr, value);
}
static inline hipError_t hipGraphInstantiate(hipGraphExec_t *exec, hipGraph_t graph, unsigned long long flags) {
  (void)flags;
  return hipGraphInstantiate(exec, graph, nullptr, nullptr, 0);
}

// The device attribute names of cuda_runtime_api.h (cudaDevAttr...) that HIP spells hipDeviceAttribute...
#define hipDevAttrMultiProcessorCount hipDeviceAttributeMultiprocessorCount
#define hipDevAttrComputeCapabilityMajor hipDeviceAttributeComputeCapabilityMajor
#define hipDevAttrComputeCapabilityMinor hipDeviceAttributeComputeCapabilityMinor

#endif  // NFCXX_HIP_SHIMS_H
