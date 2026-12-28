// conversions to and from the 16-bit floating types: a NaN keeps the top bits of its payload, and a constant evaluated
// __builtin_bit_cast from or to std::bfloat16_t has the value's bits (run.sh)
#include <cstdint>
#include <cstdio>
#include <cstring>

static unsigned bits16(const void *p) {
  uint16_t u;
  std::memcpy(&u, p, 2);
  return u;
}

__attribute__((noinline)) static void convert(float f, double d, long double l) {
  _Float16 a = f, b = d, c = l;
  __bf16 x = static_cast<__bf16>(f), y = static_cast<__bf16>(d), z = static_cast<__bf16>(l);
  float back = a;
  uint32_t u;
  std::memcpy(&u, &back, 4);
  std::printf("f16 %04x %04x %04x back %08x bf16 %04x %04x %04x\n", bits16(&a), bits16(&b), bits16(&c), u, bits16(&x),
              bits16(&y), bits16(&z));
}

union U {
  __bf16 f;
  uint16_t u;
};
struct S {
  __bf16 a, b;
};
int main() {
  // quiet and signalling NaNs of every width, with payloads in the high and low bits
  const uint32_t f32[] = {0x7fc00000, 0x7fffffff, 0xffc00001, 0x7f800001, 0x7fabcdef, 0x3f800000, 0x7f800000};
  for (uint32_t u : f32) {
    float f;
    std::memcpy(&f, &u, 4);
    convert(f, f, f);
  }
  constexpr __bf16 from = __builtin_bit_cast(__bf16, uint16_t(0x3f80));
  constexpr uint16_t to = __builtin_bit_cast(uint16_t, static_cast<__bf16>(-6.375f));
  constexpr S pair = __builtin_bit_cast(S, uint32_t(0x40003f80));
  constexpr uint32_t both = __builtin_bit_cast(uint32_t, S{static_cast<__bf16>(1.0f), static_cast<__bf16>(2.0f)});
  constexpr float as_float = static_cast<float>(from);
  U u;
  u.f = from;
  std::printf("%04x %04x %04x %04x %08x %g\n", u.u, to, bits16(&pair.a), bits16(&pair.b), both, as_float);
}
