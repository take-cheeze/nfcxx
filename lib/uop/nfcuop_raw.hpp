// Arrays as raw row-major bytes and back, for the back ends that hand buffers to a device (Metal, Core ML). Bool and Int8 are a byte
// an element. Internal to the library.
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

inline size_t raw_size(DType d) {
  switch (d) {
    case DType::Bool: case DType::Int8: return 1;
    case DType::Int32: case DType::Float32: return 4;
    case DType::Int64: case DType::Float64: return 8;
  }
  return 8;
}

// A Float32 as Float16.
inline uint16_t half_of(float f) {   // rounded to nearest even
  uint32_t x;
  std::memcpy(&x, &f, 4);
  const uint32_t sign = (x >> 16) & 0x8000u, ax = x & 0x7fffffffu;
  if (ax > 0x7f800000u) return static_cast<uint16_t>(sign | 0x7e00u);
  if (ax >= 0x477ff000u) return static_cast<uint16_t>(sign | 0x7c00u);
  if (ax < 0x38800000u) return static_cast<uint16_t>(sign | static_cast<uint32_t>(std::nearbyint(std::fabs(f) * 16777216.0f)));
  return static_cast<uint16_t>(sign | ((ax + 0xfffu + ((ax >> 13) & 1) - 0x38000000u) >> 13));
}

inline float float_of_half(uint16_t h) {
  const int e = h >> 10 & 31, m = h & 1023;
  const float v = e == 31 ? (m ? NAN : INFINITY) : e == 0 ? std::ldexp(static_cast<float>(m), -24) : std::ldexp(static_cast<float>(m + 1024), e - 25);
  return h & 0x8000 ? -v : v;
}

inline std::vector<unsigned char> raw_of(const Array& a) {
  const size_t sz = raw_size(a.dtype);
  std::vector<unsigned char> raw(sz * a.data.size() + 8);
  for (size_t k = 0; k < a.data.size(); k++) {
    const Scalar& s = a.data[k];
    unsigned char* p = raw.data() + k * sz;
    switch (a.dtype) {
      case DType::Bool: *p = s.i ? 1 : 0; break;
      case DType::Int8: { const int8_t v = static_cast<int8_t>(s.i); std::memcpy(p, &v, 1); break; }
      case DType::Int32: { const int32_t v = static_cast<int32_t>(s.i); std::memcpy(p, &v, 4); break; }
      case DType::Int64: { const int64_t v = s.i; std::memcpy(p, &v, 8); break; }
      case DType::Float32: { const float v = static_cast<float>(s.f); std::memcpy(p, &v, 4); break; }
      case DType::Float64: { const double v = s.f; std::memcpy(p, &v, 8); break; }
    }
  }
  return raw;
}

inline Array array_of(DType d, const Shape& shape, const unsigned char* raw) {
  Array a;
  a.dtype = d;
  a.shape = shape;
  const size_t sz = raw_size(d), n = static_cast<size_t>(numel(shape));
  a.data.reserve(n);
  for (size_t k = 0; k < n; k++) {
    const unsigned char* p = raw + k * sz;
    switch (d) {
      case DType::Bool: a.data.push_back(Scalar::from_int(d, *p != 0)); break;
      case DType::Int8: { int8_t v; std::memcpy(&v, p, 1); a.data.push_back(Scalar::from_int(d, v)); break; }
      case DType::Int32: { int32_t v; std::memcpy(&v, p, 4); a.data.push_back(Scalar::from_int(d, v)); break; }
      case DType::Int64: { int64_t v; std::memcpy(&v, p, 8); a.data.push_back(Scalar::from_int(d, v)); break; }
      case DType::Float32: { float v; std::memcpy(&v, p, 4); a.data.push_back(Scalar::from_double(d, v)); break; }
      case DType::Float64: { double v; std::memcpy(&v, p, 8); a.data.push_back(Scalar::from_double(d, v)); break; }
    }
  }
  return a;
}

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
