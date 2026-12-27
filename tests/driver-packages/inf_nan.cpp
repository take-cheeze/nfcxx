// The infinities and NaNs of <limits> for every floating type, at run time, as constants and as initializers: the bits are gcc's.
#include <cstring>
#include <limits>
#include <stdfloat>
template <class T, class U> bool is(T x, U want) { U u; static_assert(sizeof u == sizeof x); memcpy(&u, &x, sizeof u); return u == want; }
template <class T, class U> bool all(U inf, U quiet, U signaling) {
  typedef std::numeric_limits<T> L;
  constexpr T ci = L::infinity(), cq = L::quiet_NaN();
  static const T ss = L::signaling_NaN();
  return is(L::infinity(), inf) && is(L::quiet_NaN(), quiet) && is(L::signaling_NaN(), signaling) && is(ci, inf) && is(cq, quiet) && is(ss, signaling);
}
typedef unsigned short u16; typedef unsigned __int128 u128;
_Float16 half = __builtin_nansf16("0x1f");
_Float64 twice = __builtin_nanf64("5");
int main() {
  if (!all<float>(0x7f800000u, 0x7fc00000u, 0x7fa00000u) || !all<_Float32>(0x7f800000u, 0x7fc00000u, 0x7fa00000u)) return 1;
  if (!all<double>(0x7ffull << 52, 0xfffull << 51, 0x1ffdull << 50) || !all<_Float64>(0x7ffull << 52, 0xfffull << 51, 0x1ffdull << 50)) return 2;
  if (!all<_Float16>(u16(0x7c00), u16(0x7e00), u16(0x7d00)) || !all<std::bfloat16_t>(u16(0x7f80), u16(0x7fc0), u16(0x7fa0))) return 3;
  if (!all<_Float128>(u128(0x7fff0) << 108, u128(0x7fff8) << 108, u128(0x7fff4) << 108)) return 4;
  return !(is(half, u16(0x7c1f)) && is(twice, 0x7ff8000000000005ull) && is(__builtin_inff32(), 0x7f800000u));
}
