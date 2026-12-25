// Arrays as the raw little-endian buffers of a device (the OpenCL, CUDA, Metal, Core ML and ANE runtimes): row-major, a Bool in a byte,
// and Float32 also in 16 bits (fp16 or bf16).
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "nfcuop.hpp"
#include "nfcuop_cgen.hpp"

namespace nfcuop {

inline int64_t dtype_size(DType d) {
  switch (d) {
    case DType::Bool: case DType::Int8: return 1;
    case DType::Int32: case DType::Float32: return 4;
    case DType::Int64: case DType::Float64: return 8;
  }
  return 8;
}

inline std::vector<unsigned char> raw_of(const Array& a) {
  const size_t sz = static_cast<size_t>(dtype_size(a.dtype));
  std::vector<unsigned char> raw(sz * a.data.size() + 8);
  for (size_t k = 0; k < a.data.size(); k++) {
    const Scalar& s = a.data[k];
    unsigned char* p = raw.data() + k * sz;
    switch (a.dtype) {
      case DType::Bool: *p = s.i ? 1 : 0; break;
      case DType::Int32: { int32_t v = static_cast<int32_t>(s.i); std::memcpy(p, &v, 4); break; }
      case DType::Int64: { int64_t v = s.i; std::memcpy(p, &v, 8); break; }
      case DType::Int8: { int8_t v = static_cast<int8_t>(s.i); std::memcpy(p, &v, 1); break; }
      case DType::Float32: { float v = static_cast<float>(s.f); std::memcpy(p, &v, 4); break; }
      case DType::Float64: { double v = s.f; std::memcpy(p, &v, 8); break; }
    }
  }
  return raw;
}

// Float32 to 16 bits, rounded to nearest even: fp16 ('h', the device's convert_half_rte) or bf16 ('b').
inline uint16_t to16(float f, char fmt) {
  uint32_t x;
  std::memcpy(&x, &f, 4);
  if (fmt == 'b') {
    if ((x & 0x7fffffffu) > 0x7f800000u) return static_cast<uint16_t>((x >> 16) | 0x40);   // NaN stays NaN
    return static_cast<uint16_t>((x + 0x7fffu + ((x >> 16) & 1)) >> 16);
  }
  const uint32_t sign = (x >> 16) & 0x8000u, ax = x & 0x7fffffffu;
  if (ax > 0x7f800000u) return static_cast<uint16_t>(sign | 0x7e00u);
  if (ax >= 0x477ff000u) return static_cast<uint16_t>(sign | 0x7c00u);   // rounds past 65504: infinity
  if (ax < 0x38800000u) {   // a subnormal half (or zero): the value in units of 2^-24, rounded to nearest even
    const float a = std::fabs(f) * 16777216.0f;
    const float r = std::nearbyint(a);
    return static_cast<uint16_t>(sign | static_cast<uint32_t>(r));
  }
  const uint32_t m = ax + 0xfffu + ((ax >> 13) & 1);   // round the 13 dropped bits to nearest even
  return static_cast<uint16_t>(sign | ((m - 0x38000000u) >> 13));
}

inline std::vector<unsigned char> raw16_of(const Array& a, char fmt) {
  std::vector<unsigned char> raw(2 * a.data.size() + 8);
  for (size_t k = 0; k < a.data.size(); k++) {
    const uint16_t v = to16(static_cast<float>(a.data[k].f), fmt);
    std::memcpy(raw.data() + 2 * k, &v, 2);
  }
  return raw;
}

// 16 bits (fp16 'h' or bf16 'b') to the Float32 value, exactly
inline float from16(uint16_t v, char fmt) {
  uint32_t x;
  if (fmt == 'b') {
    x = static_cast<uint32_t>(v) << 16;
  } else {
    const uint32_t sign = (v & 0x8000u) << 16, e = (v >> 10) & 0x1f, m = v & 0x3ffu;
    if (e == 0) {   // zero or a subnormal half: m * 2^-24
      const float f = static_cast<float>(m) * 5.9604644775390625e-8f;
      std::memcpy(&x, &f, 4);
      x |= sign;
    } else if (e == 31) {
      x = sign | 0x7f800000u | (m << 13);
    } else {
      x = sign | ((e + 112) << 23) | (m << 13);
    }
  }
  float f;
  std::memcpy(&f, &x, 4);
  return f;
}

inline Array array16_of(const Shape& shape, const unsigned char* raw, char fmt) {
  Array a;
  a.dtype = DType::Float32;
  a.shape = shape;
  a.data.resize(static_cast<size_t>(numel(shape)));
  for (size_t k = 0; k < a.data.size(); k++) {
    uint16_t v;
    std::memcpy(&v, raw + 2 * k, 2);
    a.data[k].f = from16(v, fmt);
  }
  return a;
}

inline Array array_of(DType d, const Shape& shape, const unsigned char* raw) {
  Array a;
  a.dtype = d;
  a.shape = shape;
  const size_t sz = static_cast<size_t>(dtype_size(d));
  a.data.reserve(static_cast<size_t>(numel(shape)));
  for (int64_t k = 0; k < numel(shape); k++) {
    const unsigned char* p = raw + static_cast<size_t>(k) * sz;
    switch (d) {
      case DType::Bool: a.data.push_back(Scalar::from_int(d, *p != 0)); break;
      case DType::Int32: { int32_t v; std::memcpy(&v, p, 4); a.data.push_back(Scalar::from_int(d, v)); break; }
      case DType::Int64: { int64_t v; std::memcpy(&v, p, 8); a.data.push_back(Scalar::from_int(d, v)); break; }
      case DType::Int8: { int8_t v; std::memcpy(&v, p, 1); a.data.push_back(Scalar::from_int(d, v)); break; }
      case DType::Float32: { float v; std::memcpy(&v, p, 4); a.data.push_back(Scalar::from_double(d, v)); break; }
      case DType::Float64: { double v; std::memcpy(&v, p, 8); a.data.push_back(Scalar::from_double(d, v)); break; }
    }
  }
  return a;
}

inline uint16_t half_of(float f) { return to16(f, 'h'); }
inline float float_of_half(uint16_t h) { return from16(h, 'h'); }

// The value fed for an input, checked against its dtype and shape.
inline const Array& feed_of(const std::map<std::string, Array>& feeds, const CInput& in, const char* who) {
  const auto it = feeds.find(in.name);
  if (it == feeds.end()) throw Error(std::string(who) + ": no value for input " + in.name);
  const Array& a = it->second;
  if (a.dtype != in.dtype || a.shape != in.shape)
    throw Error(std::string(who) + ": input " + in.name + " is " + name(in.dtype) + to_string(in.shape) + ", given " + name(a.dtype) + to_string(a.shape));
  return a;
}

}  // namespace nfcuop
