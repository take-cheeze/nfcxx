// cuda_fp16.h for lib/vulkan (NFCXX_CUDA_TARGET=vulkan): the types of half values and what host code does with them. The device
// code has the prelude's.
#ifndef NFCXX_VULKAN_CUDA_FP16_H
#define NFCXX_VULKAN_CUDA_FP16_H
#include <cuda_runtime.h>
#include <cstring>

struct __half_raw { unsigned short x; };
struct __align__(4) __half2_raw { unsigned short x, y; };
struct __half {
  unsigned short __x;
  operator __half_raw() const { return __half_raw{__x}; }
};
struct __align__(4) __half2 {
  __half x, y;
  operator __half2_raw() const { return __half2_raw{x.__x, y.__x}; }
};
typedef __half half;
typedef __half2 half2;

inline float __half2float(__half h) {
  const unsigned s = (h.__x & 0x8000u) << 16, e = h.__x >> 10 & 31u, m = h.__x & 1023u;
  unsigned u;
  float f;
  if (e == 31) u = s | 0x7f800000u | m << 13;
  else if (e) u = s | (e + 112u) << 23 | m << 13;
  else { f = static_cast<float>(m) * 0x1p-24f; return s ? -f : f; }
  std::memcpy(&f, &u, 4);
  return f;
}
inline __half __float2half(float f) {   // to the nearest, a tie to the even one
  unsigned u;
  std::memcpy(&u, &f, 4);
  const unsigned s = u >> 16 & 0x8000u, a = u & 0x7fffffffu;
  unsigned r;
  if (a > 0x7f800000u) r = 0x7e00u | (a >> 13 & 0x1ffu);
  else if (a >= 0x477ff000u) r = 0x7c00u;
  else if (a < 0x33000001u) r = 0;
  else {
    const unsigned e = a >> 23, m = e < 113 ? (a & 0x7fffffu) | 0x800000u : a - 0x38000000u, sh = e < 113 ? 126 - e : 13;
    r = m >> sh;
    const unsigned rest = m & ((1u << sh) - 1), half = 1u << (sh - 1);
    r += rest > half || (rest == half && (r & 1u));
  }
  return __half{static_cast<unsigned short>(s | r)};
}
inline unsigned short __half_as_ushort(__half h) { return h.__x; }
inline __half __ushort_as_half(unsigned short u) { return __half{u}; }
inline __half __float2half_rn(float f) { return __float2half(f); }
inline __half2 __floats2half2_rn(float x, float y) { return __half2{__float2half(x), __float2half(y)}; }
inline float __low2float(__half2 v) { return __half2float(v.x); }
inline float __high2float(__half2 v) { return __half2float(v.y); }
inline __half2 make_half2(__half x, __half y) { return __half2{x, y}; }
#endif
