// the classes of _Float16 and std::bfloat16_t values (TYPE is given by run.sh)
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <stdfloat>
using B = TYPE;
int main() { for (unsigned h : {0u, 0x8000u, 1u, 0x7fu, 0x80u, 0x3f80u, 0xbf80u, 0x7f7fu, 0x7f80u, 0xff80u, 0x7fc0u, 0xffc0u, 0x7f81u}) { B b = std::bit_cast<B>((std::uint16_t)h); std::printf("%x %d %d %d %d %d %d\n", h, std::isnan(b), std::isinf(b), std::isfinite(b), std::isnormal(b), std::signbit(b), std::fpclassify(b)); } }
