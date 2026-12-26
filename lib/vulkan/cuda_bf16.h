// cuda_bf16.h for lib/vulkan: the types of bfloat16 values and what host code does with them. The device code has the prelude's.
#ifndef NFCXX_VULKAN_CUDA_BF16_H
#define NFCXX_VULKAN_CUDA_BF16_H
#include <cuda_fp16.h>

struct __nv_bfloat16 { unsigned short __x; };
struct __align__(4) __nv_bfloat162 { __nv_bfloat16 x, y; };

inline float __bfloat162float(__nv_bfloat16 h) {
  const unsigned u = static_cast<unsigned>(h.__x) << 16;
  float f;
  std::memcpy(&f, &u, 4);
  return f;
}
inline __nv_bfloat16 __float2bfloat16(float f) {   // to the nearest, a tie to the even one
  unsigned u;
  std::memcpy(&u, &f, 4);
  if ((u & 0x7fffffffu) > 0x7f800000u) return __nv_bfloat16{0x7fffu};
  return __nv_bfloat16{static_cast<unsigned short>((u + 0x7fffu + (u >> 16 & 1u)) >> 16)};
}
inline __nv_bfloat162 make_bfloat162(__nv_bfloat16 x, __nv_bfloat16 y) { return __nv_bfloat162{x, y}; }
#endif
