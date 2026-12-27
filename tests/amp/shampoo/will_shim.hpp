// The names shampoo's shaders (github.com/wx257osn2/shampoo) take from its `will` library, over <amp_graphics.h>: enough to
// render them offscreen. Written for this test; nothing here is will's or shampoo's code.
#pragma once
#include <amp.h>
#include <amp_graphics.h>
#include <amp_math.h>

namespace will {
namespace amp {
using concurrency::accelerator;
using concurrency::accelerator_view;
using concurrency::extent;
using concurrency::index;
using concurrency::parallel_for_each;
using concurrency::graphics::float_2;
using concurrency::graphics::float_3;
using concurrency::graphics::float_4;
using concurrency::graphics::texture;
using concurrency::graphics::texture_view;
using concurrency::graphics::unorm;
using concurrency::graphics::unorm_3;
using concurrency::graphics::unorm_4;

// pixel coordinates with y upwards, as GLSL has them
inline float_2 get_coord(const index<2> &i, const float_2 &resolution) restrict(cpu, amp) {
  return float_2((float)i[1], resolution.y - (float)i[0]);
}

namespace shader {
namespace fm = concurrency::fast_math;

inline float_2 vec2(float x) restrict(cpu, amp) { return float_2(x); }
inline float_2 vec2(float x, float y) restrict(cpu, amp) { return float_2(x, y); }
inline float_3 vec3(float x) restrict(cpu, amp) { return float_3(x); }
inline float_3 vec3(float x, float y, float z) restrict(cpu, amp) { return float_3(x, y, z); }
inline float_3 vec3(const float_2 &a, float z) restrict(cpu, amp) { return float_3(a.x, a.y, z); }
inline float_3 vec3(float x, const float_2 &a) restrict(cpu, amp) { return float_3(x, a.x, a.y); }
inline float_4 vec4(float x) restrict(cpu, amp) { return float_4(x); }
inline float_4 vec4(float x, float y, float z, float w) restrict(cpu, amp) { return float_4(x, y, z, w); }
inline float_4 vec4(const float_3 &a, float w) restrict(cpu, amp) { return float_4(a.x, a.y, a.z, w); }

inline unorm_3 unorm3(float x) restrict(cpu, amp) { return unorm_3(unorm(x)); }
inline unorm_4 unorm4(float x) restrict(cpu, amp) { return unorm_4(unorm(x)); }
inline unorm_4 unorm4(const float_4 &v) restrict(cpu, amp) { return unorm_4(v); }
inline unorm_4 unorm4(const float_3 &v, float w) restrict(cpu, amp) {
  return unorm_4(unorm(v.x), unorm(v.y), unorm(v.z), unorm(w));
}
inline unorm_4 unorm4(const unorm_3 &v, float w) restrict(cpu, amp) { return unorm4(vec3(v.x, v.y, v.z), w); }
inline unorm_4 operator*(const unorm_4 &v, float s) restrict(cpu, amp) {
  return unorm_4(unorm(v.r * s), unorm(v.g * s), unorm(v.b * s), unorm(v.a * s));
}

// scalars
inline float abs(float x) restrict(cpu, amp) { return x < 0 ? -x : x; }
inline float min(float a, float b) restrict(cpu, amp) { return b < a ? b : a; }
inline float max(float a, float b) restrict(cpu, amp) { return a < b ? b : a; }
inline float floor(float x) restrict(cpu, amp) { return __builtin_floorf(x); }
inline float ceil(float x) restrict(cpu, amp) { return __builtin_ceilf(x); }
inline float sin(float x) restrict(cpu, amp) { return __builtin_sinf(x); }
inline float cos(float x) restrict(cpu, amp) { return __builtin_cosf(x); }
inline float sqrt(float x) restrict(cpu, amp) { return __builtin_sqrtf(x); }
inline float pow(float x, float y) restrict(cpu, amp) { return __builtin_powf(x, y); }
inline float fract(float x) restrict(cpu, amp) { return x - floor(x); }
inline float mod(float x, float y) restrict(cpu, amp) { return x - floor(x / y) * y; }
inline float mix(float a, float b, float t) restrict(cpu, amp) { return a * (1.0f - t) + b * t; }
inline float clamp(float x, float lo, float hi) restrict(cpu, amp) { return min(max(x, lo), hi); }

// vectors, a component at a time
#define NFCXX_V2(F) float_2(F(0), F(1))
#define NFCXX_V3(F) float_3(F(0), F(1), F(2))
#define NFCXX_V4(F) float_4(F(0), F(1), F(2), F(3))
#define NFCXX_UNARY(name, T, V)                                                                   \
  inline T name(const T &a) restrict(cpu, amp) {                                                  \
    return V(NFCXX_##name);                                                                       \
  }
#define NFCXX_abs(i) abs(a[i])
#define NFCXX_floor(i) floor(a[i])
#define NFCXX_ceil(i) ceil(a[i])
#define NFCXX_sin(i) sin(a[i])
#define NFCXX_cos(i) cos(a[i])
#define NFCXX_fract(i) fract(a[i])
#define NFCXX_FOR_SIZES(T, V)                                                                          \
  NFCXX_UNARY(abs, T, V) NFCXX_UNARY(floor, T, V) NFCXX_UNARY(ceil, T, V) NFCXX_UNARY(sin, T, V)       \
  NFCXX_UNARY(cos, T, V) NFCXX_UNARY(fract, T, V)
NFCXX_FOR_SIZES(float_2, NFCXX_V2)
NFCXX_FOR_SIZES(float_3, NFCXX_V3)
NFCXX_FOR_SIZES(float_4, NFCXX_V4)

#define NFCXX_MODS(i) mod(a[i], s)
#define NFCXX_MODV(i) mod(a[i], b[i])
#define NFCXX_MAXS(i) max(a[i], s)
#define NFCXX_POWV(i) pow(a[i], b[i])
#define NFCXX_MIXS(i) mix(a[i], b[i], s)
#define NFCXX_CLAMP(i) clamp(a[i], lo, hi)
#define NFCXX_BINARY(T, V)                                                                                 \
  inline T mod(const T &a, float s) restrict(cpu, amp) { return V(NFCXX_MODS); }                          \
  inline T mod(const T &a, const T &b) restrict(cpu, amp) { return V(NFCXX_MODV); }                       \
  inline T max(const T &a, float s) restrict(cpu, amp) { return V(NFCXX_MAXS); }                          \
  inline T pow(const T &a, const T &b) restrict(cpu, amp) { return V(NFCXX_POWV); }                       \
  inline T mix(const T &a, const T &b, float s) restrict(cpu, amp) { return V(NFCXX_MIXS); }              \
  inline T clamp(const T &a, float lo, float hi) restrict(cpu, amp) { return V(NFCXX_CLAMP); }
NFCXX_BINARY(float_2, NFCXX_V2)
NFCXX_BINARY(float_3, NFCXX_V3)
NFCXX_BINARY(float_4, NFCXX_V4)

inline float dot(const float_2 &a, const float_2 &b) restrict(cpu, amp) { return a.x * b.x + a.y * b.y; }
inline float dot(const float_3 &a, const float_3 &b) restrict(cpu, amp) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float length(const float_2 &a) restrict(cpu, amp) { return sqrt(dot(a, a)); }
inline float length(const float_3 &a) restrict(cpu, amp) { return sqrt(dot(a, a)); }
inline float_3 normalize(const float_3 &a) restrict(cpu, amp) {
  const float l = length(a);
  return l < 1.1920929e-7f ? float_3(0.0f) : a / l;
}
inline float_3 cross(const float_3 &a, const float_3 &b) restrict(cpu, amp) {
  return float_3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
inline float_3 reflect(const float_3 &i, const float_3 &n) restrict(cpu, amp) { return i - 2.0f * dot(n, i) * n; }
}  // namespace shader
}  // namespace amp
}  // namespace will
