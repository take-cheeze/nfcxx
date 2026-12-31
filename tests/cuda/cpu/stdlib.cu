// The standard library's names that device code may use (cuda-rewrite's builtins under their qualified names: the device unit
// has no host headers): min, max, clamp, swap, move, forward, exchange, abs, the classification of floats, the math's
// overloads, numeric_limits, pair, array, the type traits, the sequential algorithms, the function objects, tuple, complex,
// optional, bitset, span and <bit>. The same function runs on the host with the host's library.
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
#include <complex>
#include <functional>
#include <iterator>
#include <numeric>
#include <optional>
#include <bitset>
#include <tuple>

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

// the algorithms (sequential, in a kernel's own arrays), the function objects, tuple, complex and optional
#define NW 17
struct Item { int key; int at; };
__host__ __device__ inline std::tuple<int, float, long> triple(int i) { return std::make_tuple(i, 1.5f, 7L * i); }
__host__ __device__ inline std::optional<int> even_half(int i) { if (i & 1) return std::nullopt; return i / 2; }
__host__ __device__ inline double value2(int k, int i) {
  int a[16], b[16];
  for (int j = 0; j < 16; j++) a[j] = (i * 37 + j * 101) % 53 - 20;
  switch (k) {
    case 0: { std::fill(b, b + 16, 3); std::fill_n(b, 4, i); std::copy(a + 2, a + 6, b + 8); std::copy_n(a, 2, b + 14); std::reverse(b, b + 16); std::replace(b, b + 16, 3, -1);
              long s = 0; for (int j = 0; j < 16; j++) s = s * 3 + b[j]; return (double)s; }
    case 1: { std::sort(a, a + 16); long s = std::is_sorted(a, a + 16); for (int j = 0; j < 16; j++) s = s * 5 + a[j]; return (double)s; }
    case 2: { std::sort(std::begin(a), std::end(a), std::greater<int>()); long s = std::is_sorted(a, a + 16, std::greater<>()); for (int j = 0; j < 16; j += 3) s = s * 7 + a[j]; return (double)s; }
    case 3: { Item it[12]; for (int j = 0; j < 12; j++) it[j] = Item{a[j] % 4, j};
              std::stable_sort(it, it + 12, [](const Item &x, const Item &y) { return x.key < y.key; });
              long s = 0; for (int j = 0; j < 12; j++) s = s * 13 + it[j].at; return (double)s; }
    case 4: { std::sort(a, a + 16); const int v = a[i % 16];
              return (std::lower_bound(a, a + 16, v) - a) + 100 * (std::upper_bound(a, a + 16, v) - a) + 10000 * std::binary_search(a, a + 16, 5) + 20000 * std::binary_search(a, a + 16, v)
                     + 100000.0 * (std::lower_bound(a, a + 16, v, std::less<int>()) - a); }
    case 5: return (std::find(a, a + 16, a[i % 16]) - a) + 100 * (std::find_if(a, a + 16, [](int v) { return v > 20; }) - a) + 10000 * std::count(a, a + 16, a[3])
                   + 100000.0 * std::count_if(a, a + 16, [](int v) { return v < 0; });
    case 6: return std::all_of(a, a + 16, [](int v) { return v > -21; }) + 2 * std::any_of(a, a + 16, [](int v) { return v == 0; }) + 4 * std::none_of(a, a + 16, [](int v) { return v > 30; })
                   + 8 * (std::min_element(a, a + 16) - a) + 200 * (std::max_element(a, a + 16) - a) + 5000 * *std::max_element(a, a + 16, std::less<>()) + (double)*std::min_element(a, a + 16);
    case 7: { std::iota(b, b + 16, i); const long sum = std::accumulate(a, a + 16, 0L), prod = std::inner_product(a, a + 16, b, 0L);
              std::partial_sum(a, a + 16, b); long s = b[15]; std::adjacent_difference(b, b + 16, b); s += std::equal(a, a + 16, b) * 1000;
              return (double)(sum + 3 * prod + s) + std::accumulate(a, a + 4, 1.0, std::multiplies<double>()); }
    case 8: { std::transform(a, a + 16, b, [i](int v) { return v * 2 + i; }); std::transform(a, a + 16, b, b, std::plus<int>()); long s = 0;
              std::for_each(b, b + 16, [&s](int v) { s += v; }); int c[16]; const long kept = std::copy_if(b, b + 16, c, [](int v) { return v % 2 == 0; }) - c;
              std::swap_ranges(a, a + 4, b); return (double)(s + 1000 * kept + a[0] + b[3]) + std::distance(a, a + 7) + *std::next(a, 2) + *std::prev(a + 16) + std::size(a); }
    case 9: return std::gcd(i + 12, 18) + 100 * std::lcm(i % 9 + 1, 6) + 10000.0 * std::gcd(-48, i + 1);
    case 10: { auto t = triple(i); int x; float y; long z; std::tie(x, y, z) = t; std::get<1>(t) += 1; auto [p, q, r] = triple(i + 1);
               return x + y + z + std::get<0>(t) + std::get<1>(t) + std::get<2>(t) + p + q + r + std::tuple_size<std::tuple<int, float, long>>::value; }
    case 11: { std::complex<float> c((float)(i - 100), 2.0f), d(0.5f, -1.0f); std::complex<float> e = c * d + c / d - d; e *= 2.0f; e += std::conj(c);
               return e.real() + 3 * e.imag() + std::norm(d) + (c == c) + 2 * (c != d) + std::real(-c) + std::imag(2.0f * d); }
    case 12: { std::complex<double> c(i * 0.5, 1.25), d(2.0, 0.5); const std::complex<double> e = (c + d) * (c - d) / d + 1.0; return e.real() - 2 * e.imag(); }
    case 13: { const std::optional<int> h = even_half(i); std::optional<float> f; const float before = f.value_or(2.5f); f = 4.0f;
               return (h ? *h : -1) + 100 * h.has_value() + h.value_or(-7) + before + *f + f.has_value(); }
    case 14: return std::less<int>()(i, 100) + 2 * std::greater<>()(i, 100.5) + 4 * std::equal_to<int>()(i, 7) + std::plus<>()(i, 0.5) + std::minus<int>()(i, 3) + std::multiplies<>()(i, 2L)
                    + std::negate<int>()(i) + std::logical_and<>()(i > 3, i < 9) + std::bit_xor<int>()(i, 5) + std::divides<int>()(i, 3) + std::modulus<int>()(i, 3);
    case 15: { std::bitset<100> m, o(0xf0f0u + (unsigned)i); for (int j = 0; j < 100; j += i % 7 + 2) m.set(j); m.flip(3); m.reset(4); o.set(99); const std::bitset<100> x = (m & o) | (~m ^ o);
               std::bitset<8> small(0xa5); small.flip();
               return m.count() + 100 * o.count() + 10000 * x.count() + 1000000.0 * (m.test(6) + 2 * m[3] + 4 * o.any() + 8 * m.none() + 16 * (m == o) + 32 * (m != o) + 64 * small.all())
                      + (double)(o & std::bitset<100>(0xffffu)).to_ulong() + small.to_ulong() + m.size(); }
    default: { float f[8]; for (int j = 0; j < 8; j++) f[j] = (float)((i * 7 + j * 13) % 17) * 0.25f; std::sort(f, f + 8); std::nth_element(a, a + 8, a + 16);
               return f[0] + 2 * f[7] + a[8] + (std::upper_bound(f, f + 8, 2.0f) - f); }
  }
}
// <bit> (C++20 on the host; a kernel has it whatever its standard): against the bits counted by hand. And the absolute value
// of a complex number, which this driver's host side does not link.
__device__ long span_sum(unsigned x) {   // std::span (C++20 on the host too)
  int a[6] = {1, 2, 3, 4, 5, (int)(x % 50)};
  std::array<int, 3> r{7, 8, 9};
  std::span<int> s(a), t(r), u(a + 1, 3);
  long v = 0;
  for (int e : s.subspan(2)) v += e;
  s[0] = 10;
  return v + (long)s.size() * 100 + t.back() + u.front() + s.first(2)[0] + s.last(1)[0] + (long)t.size_bytes() + s.empty() + a[0];
}
__device__ long bits_value(unsigned x, unsigned long long y) {
  return std::popcount(x) + 100L * std::countl_zero(x) + 10000L * std::countr_zero(x) + 1000000L * std::has_single_bit(x) + 2000000L * std::bit_width(x)
         + (long)(std::rotl(x, 5) % 1000) * 100000000L + std::popcount(y) * 7 + std::countl_zero(y) * 11 + (long)(std::rotr(y, 9) % 997) + (long)std::bit_ceil(x % 1000u) + (long)std::bit_floor(x % 1000u)
         + span_sum(x)
         + (long)(std::abs(std::complex<float>(3.0f, 4.0f)) + std::abs(std::complex<double>(5.0, 12.0)) + 0.5);
}

__global__ void k(double *p, int n) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  for (int v = 0; v < NV; v++) p[v * n + i] = value(v, i);
  for (int v = 0; v < NW; v++) p[(NV + v) * n + i] = value2(v, i);
  p[(NV + NW) * n + i] = (double)bits_value((unsigned)i * 2654435761u + (i == 5), ((unsigned long long)i * 0x9e3779b97f4a7c15ull) >> (i % 40));
}

int main(int argc, char **argv) {
  const int n = 200;
  // which values the device has: all on a processor and a DSP (argv[1] = "cpu"), the first 22 on a GPU
  const int nv = argc > 1 ? NV : 22;
  const size_t bytes = (NV + NW + 1) * n * sizeof(double);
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
  for (int v = 0; v < NW; v++)
    for (int i = 0; i < n; i++) {
      const double got = h[(NV + v) * n + i], want = value2(v, i), tol = v == 11 || v == 12 ? 1e-4 * (1 + std::fabs(want)) : 0;
      if (!(std::fabs(got - want) <= tol)) { if (wrong++ < 12) printf("wrong: value2 %d at %d: %.17g, expected %.17g\n", v, i, got, want); }
    }
  for (int i = 0; i < n; i++) {
    const unsigned x = (unsigned)i * 2654435761u + (i == 5);
    const unsigned long long y = ((unsigned long long)i * 0x9e3779b97f4a7c15ull) >> (i % 40);
    const int lz = x ? __builtin_clz(x) : 32, tz = x ? __builtin_ctz(x) : 32, width = 32 - lz, m = (int)(x % 1000u);
    long ceil2 = 1, floor2 = 0;
    while (ceil2 < m) ceil2 *= 2;
    for (long b = 1; b <= m; b *= 2) floor2 = b;
    const long want = __builtin_popcount(x) + 100L * lz + 10000L * tz + 1000000L * (x && !(x & (x - 1))) + 2000000L * width + (long)(((x << 5) | (x >> 27)) % 1000) * 100000000L
                      + __builtin_popcountll(y) * 7 + (y ? __builtin_clzll(y) : 64) * 11 + (long)(((y >> 9) | (y << 55)) % 997) + ceil2 + floor2 + 18 + (3 + 4 + 5 + (long)(x % 50) + 600 + 9 + 2 + 10 + (long)(x % 50) + 12 + 10);
    if (h[(NV + NW) * n + i] != (double)want) { if (wrong++ < 12) printf("wrong: bits at %d: %.17g, expected %ld\n", i, h[(NV + NW) * n + i], want); }
  }
  printf("stdlib: %d wrong\n", wrong);
  return wrong != 0;
}
