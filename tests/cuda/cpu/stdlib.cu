// The standard library's names that device code may use (cuda-rewrite's builtins under their qualified names: the device unit
// has no host headers): min, max, clamp, swap, move, forward, exchange, abs, the classification of floats, the math's
// overloads, numeric_limits, pair, array and the type traits. The same function runs on the host with the host's library.
// Prints "stdlib: 0 wrong".
#include <cuda_runtime.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <type_traits>
#include <utility>

#define NV 28
struct ByKey { __host__ __device__ bool operator()(const std::pair<int, float> &a, const std::pair<int, float> &b) const { return a.first < b.first; } };
template <class T> __host__ __device__ typename std::enable_if<std::is_integral<T>::value, int>::type kind(T) { return 1; }
template <class T> __host__ __device__ typename std::enable_if<std::is_floating_point<T>::value, int>::type kind(T) { return 2; }
template <class T> __host__ __device__ T pass(T &&v) { return std::forward<T>(v); }

__host__ __device__ inline double value(int k, int i) {
  // (exact products: a device may fuse a product and a sum, which rounds once where the host rounds twice)
  const float x = (float)(3 * i - 160) * 0.125f, pos = (float)(i + 6) * 0.0625f;
  const double xd = x, pd = pos;
  switch (k) {
    case 0: return std::min(i, 77) + std::max(x, 3.5f) + std::min(xd, -1.25) + std::max(3u, (unsigned)i) + std::min<long>(i, 5L);
    case 1: return std::clamp(x, -5.0f, 5.0f) + std::clamp(i, 10, 20);
    case 2: { int a = i, b = 2 * i + 1; std::swap(a, b); float c = x, d = pos; std::swap(c, d); return a * 3 - b + c - 2 * d; }
    case 3: { int a = i; const int old = std::exchange(a, i + 5); int b = std::move(a); return old * 100 + b + pass(i) + pass(2.5f); }
    case 4: return std::abs(i - 100) + std::abs(x) + std::abs(-xd) + (double)std::abs((long long)i - 5000000000LL);
    case 5: return std::isnan(x) + 2 * std::isinf(x) + 4 * std::isfinite(x) + 8 * std::signbit(x) + 16 * std::signbit(-xd) + 32 * std::isnan(xd - xd);
    case 6: { const float inf = std::numeric_limits<float>::infinity(), nan = std::numeric_limits<float>::quiet_NaN();
              return std::isinf(inf) + 2 * std::isnan(nan) + 4 * std::isfinite(inf) + 8 * std::isinf(-(double)inf) + 16 * std::isnan((double)nan) + 32 * std::signbit(-0.0f); }
    case 7: return std::sqrt(pos) + std::fabs(x) + std::floor(x) + std::ceil(x) + std::trunc(x) + std::round(x);
    case 8: return std::exp(pos / 4) + std::log(pos) + std::log2(pos) + std::pow(pos, 1.5f);
    case 9: return std::sin(x) + std::cos(x) + std::tanh(x / 8);
    case 10: return std::fmin(x, 1.0f) + std::fmax(x, 1.0f) + std::fma(x, 2.0f, 1.0f);
    case 11: return std::sqrt(pd) + std::pow(pd, 2.5) + std::round(xd) + std::trunc(xd);
    case 12: return std::numeric_limits<int>::max() + (double)std::numeric_limits<int>::min() + std::numeric_limits<unsigned>::max() + (double)std::numeric_limits<long long>::max();
    case 13: return (double)std::numeric_limits<float>::max() + std::numeric_limits<float>::epsilon() + (double)std::numeric_limits<float>::min() * 0x1p126 + std::numeric_limits<float>::lowest() * 0.5;
    case 14: return std::numeric_limits<double>::epsilon() * 0x1p52 + std::numeric_limits<double>::max() * 0x1p-1000 + std::numeric_limits<uint8_t>::max() + std::numeric_limits<short>::min()
                    + std::numeric_limits<int>::digits + std::numeric_limits<float>::digits + std::numeric_limits<int>::is_signed + 2 * std::numeric_limits<float>::is_integer;
    case 15: { std::pair<int, float> p{i, 1.5f}, q = std::make_pair(i + 1, 2.5f); const auto &m = std::max(p, q, ByKey{}); return m.first * m.second + (p < q) + 2 * (p == q) + 4 * (p != q); }
    case 16: { std::array<float, 5> a{1, 2, 3, 4, 5}; a[i % 5] = x; float s = 0; for (float v : a) s += v; return s + a.size() + a.front() + a.back() + *a.data() + (a.end() - a.begin()); }
    case 17: { std::array<int, 4> a; a.fill(i); a.back() = 7; const std::array<int, 4> &c = a; return c[0] + c[3] + c.front() + (c.empty() ? 100 : 0); }
    case 18: return std::is_same<int, int>::value + 2 * std::is_same<int, float>::value + 4 * std::is_integral<const unsigned>::value + 8 * std::is_integral<float>::value
                    + 16 * std::is_floating_point<double>::value + 32 * std::is_arithmetic<char>::value + 64 * std::is_signed<int>::value + 128 * std::is_unsigned<int>::value
                    + 256 * std::is_unsigned<unsigned char>::value + 512 * std::is_signed<float>::value;
    case 19: { std::remove_const<const int>::type a = i; a += 1; std::remove_reference<int &>::type b = a; std::decay<const float &>::type c = 1.5f; c += 1;
               std::conditional<sizeof(long) == 8, long, int>::type d = 1L << 40; std::remove_cv<const volatile int>::type e = 3; e++;
               return a + b + c + (double)d + e + std::is_same<std::decay<const int &>::type, int>::value; }
    case 20: return kind(i) * 10 + kind(x) + kind(xd) * 100 + kind((unsigned char)3) * 1000;
    case 21: { std::size_t z = sizeof(std::array<double, 3>); std::int64_t l = -5 - i; std::uint16_t u = 65535; std::int8_t t = -3; return (double)z + l + u + t; }
#if !defined(__CUDA_ARCH__) || defined(__NFCXX_CPU__)   // the rest of the math is the C library's: the host, a processor, a DSP
    case 22: return std::tan(pos) + std::asin(pos / 16) + std::acos(pos / 16) + std::atan(x) + std::atan2(x, 2.0f) + std::sinh(x / 8) + std::cosh(x / 8);
    case 23: return std::exp2(pos) + std::log10(pos) + std::cbrt(pos) + std::erfc(pos / 4) + std::lgamma(pos) + std::tgamma(pos) + std::hypot(x, 2.0f) + std::fmod(x, 2.5f);
    case 24: return std::copysign(pos, x) + std::fdim(x, 1.0f) + std::remainder(x, 2.5f) + std::asinh(x) + std::acosh(pos + 1) + std::atanh(pos / 16) + std::logb(pos * 100);
    case 25: return std::exp(pd / 4) + std::log(pd) + std::sin(xd) + std::cos(xd) + std::tanh(xd / 8) + std::floor(xd) + std::ceil(xd) + std::fabs(xd) + std::fmin(xd, 1.0) + std::fmax(xd, 1.0);
    case 26: return std::atan2(xd, 2.0) + std::hypot(xd, 2.0) + std::fmod(xd, 2.5) + std::cbrt(pd) + std::erf(pd / 4) + std::log1p(pd) + std::expm1(pd / 4) + std::fma(xd, 2.0, 1.0);
    case 27: return (double)std::lround(x) + std::lround(xd) + std::nearbyint(x) + std::rint(xd);
#endif
    default: return 0;
  }
}

__global__ void k(double *p, int n) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  for (int v = 0; v < NV; v++) p[v * n + i] = value(v, i);
}

int main(int argc, char **argv) {
  const int n = 200;
  // which values the device has: all on a processor and a DSP (argv[1] = "cpu"), the first 22 on a GPU
  const int nv = argc > 1 ? NV : 22;
  const size_t bytes = NV * n * sizeof(double);
  double *d, *h = (double *)malloc(bytes);
  cudaMalloc(&d, bytes);
  k<<<(n + 63) / 64, 64>>>(d, n);
  cudaMemcpy(h, d, bytes, cudaMemcpyDeviceToHost);
  int wrong = 0;
  for (int v = 0; v < nv; v++)
    for (int i = 0; i < n; i++) {
      const double got = h[v * n + i], want = value(v, i), tol = v >= 7 && v <= 11 || v >= 22 ? 4e-6 * (1 + std::fabs(want)) : 0;
      if (!(std::fabs(got - want) <= tol)) { if (wrong++ < 12) printf("wrong: value %d at %d: %.17g, expected %.17g\n", v, i, got, want); }
    }
  printf("stdlib: %d wrong\n", wrong);
  return wrong != 0;
}
