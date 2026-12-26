// A bit-accurate model of the inner product of NVIDIA's tensor cores: d = c + sum a[i] * b[i], as one mma instruction computes it.
// After F. A. Khattak and M. Mikaitis, "Accurate Models of NVIDIA Tensor Cores", ACM TACO 23(3), 2026, doi:10.1145/3830409.
//
// The products are exact and are not normalised. They and c are aligned to the largest exponent, cut (not rounded) to `frac`
// bits below it, summed exactly, and the sum is cut to a float.
#pragma once
#include <cstdint>
#include <cstring>

#if defined(__CUDACC__) || defined(__NFCXX_CUDA__)
#define NFCXX_TC_FN __host__ __device__ inline
#else
#define NFCXX_TC_FN inline
#endif

namespace nfcxx_tc {

struct Format { int exp, man; bool ieee; };   // bits of the exponent and the fraction; ieee: the largest exponent is inf and NaN
constexpr Format kF16{5, 10, true}, kBF16{8, 7, true}, kTF32{8, 10, true}, kE5M2{5, 2, true}, kE4M3{4, 3, false};

struct Core { int frac, low; };               // the bits kept below the largest exponent; the least exponent to align to
// Checked on an RTX 5050 (tests/cuda/mma/model.cu): every product of an instruction is in one sum, 16 of f16 and bf16, 8 of tf32 and
// 32 of the 8-bit formats. The paper has other generations, not checked here: V100 23 bits and sums of 4; A100 and Ada 24 bits, sums
// of 8 (tf32: 4) and -132; H100 as here, but its mma.sync of 8-bit formats is two sums of 16, and c is added after them.
constexpr Core kBlackwell{25, -133};

struct Num { int sign, e, kind; uint32_t m; };   // m * 2^(e - man); kind 0 finite, 1 inf, 2 NaN
NFCXX_TC_FN Num decode(uint32_t v, Format f) {
  const uint32_t frac = v & ((1u << f.man) - 1u), top = (1u << f.exp) - 1u, e = v >> f.man & top;
  const int bias = (1 << (f.exp - 1)) - 1;
  Num n{static_cast<int>(v >> (f.exp + f.man) & 1u), (e ? static_cast<int>(e) : 1) - bias, 0, frac | (e ? 1u << f.man : 0u)};
  if (f.ieee ? e == top : (e == top && frac == (1u << f.man) - 1u)) n.kind = f.ieee && frac == 0 ? 1 : 2;
  return n;
}
NFCXX_TC_FN float from_bits(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
NFCXX_TC_FN uint32_t to_bits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

// `a` and `b`: the bits of n values
NFCXX_TC_FN float dot(const uint32_t *a, const uint32_t *b, int n, float c, Format f, Core core) {
  const Format f32{8, 23, true};
  const Num z = decode(to_bits(c), f32);
  int top = z.m ? z.e : core.low;
  bool plus = z.kind == 1 && !z.sign, minus = z.kind == 1 && z.sign, nan = z.kind == 2;
  for (int i = 0; i < n; i++) {
    const Num x = decode(a[i], f), y = decode(b[i], f);
    if (x.kind || y.kind) {
      if (x.kind == 2 || y.kind == 2 || (x.kind == 0 && x.m == 0) || (y.kind == 0 && y.m == 0)) nan = true;
      else (x.sign != y.sign ? minus : plus) = true;
    } else if (x.m && y.m && x.e + y.e > top) top = x.e + y.e;
  }
  if (nan || (plus && minus)) return from_bits(0x7fffffffu);
  if (plus || minus) return from_bits(plus ? 0x7f800000u : 0xff800000u);
  int64_t sum = 0;   // in units of 2^(top - frac)
  for (int i = 0; i <= n; i++) {
    uint64_t m;
    int s, sign;
    if (i < n) {
      const Num x = decode(a[i], f), y = decode(b[i], f);
      m = static_cast<uint64_t>(x.m) * y.m; s = x.e + y.e - 2 * f.man; sign = x.sign ^ y.sign;
    } else { m = z.m; s = z.e - 23; sign = z.sign; }
    if (!m) continue;
    s -= top - core.frac;
    m = s >= 0 ? m << s : s > -64 ? m >> -s : 0;
    sum += sign ? -static_cast<int64_t>(m) : static_cast<int64_t>(m);
  }
  if (sum == 0) return 0.0f;
  const uint32_t neg = sum < 0 ? 0x80000000u : 0u;
  uint64_t m = static_cast<uint64_t>(sum < 0 ? -sum : sum);
  int high = 63;
  while (!(m >> high & 1)) high--;
  int e = top - core.frac + high;            // of the leading bit
  if (e > 127) return from_bits(neg | 0x7f800000u);
  const int low = e < -126 ? -149 : e - 23;  // the exponent of the result's last bit
  const int s = low - (top - core.frac);
  m = s >= 0 ? (s < 64 ? m >> s : 0) : m << -s;
  if (!m) return 0.0f;                       // cut to nothing: +0, also when the sum is negative
  return from_bits(neg | (e < -126 ? static_cast<uint32_t>(m) : static_cast<uint32_t>(e + 127) << 23 | (static_cast<uint32_t>(m) & 0x7fffffu)));
}

}  // namespace nfcxx_tc
