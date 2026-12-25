// arm64: its conditions, and which numbers its instructions have room for.
#pragma once
#include <cstdint>

namespace cg::a64 {

enum Cond : uint8_t { Eq, Ne, Hs, Lo, Mi, Pl, Vs, Vc, Hi, Ls, Ge, Lt, Gt, Le };

bool logimm(uint64_t x, bool wide);   // as the constant of and, or, xor (a64-isel.cpp)

// as fmov's constant: a sign, 4 bits behind the 1, and an exponent of -3 to 4
inline bool fpimm(int64_t v, bool wide) {
  int frac = wide ? 52 : 23, e = (int)(v >> frac & (wide ? 2047 : 255)) - (wide ? 1023 : 127);
  return !(v & ((1ll << (frac - 4)) - 1)) && e >= -3 && e <= 4;
}

}  // namespace cg::a64
