// A hash of each float operation's results over the same pseudo-random operands, for features.cpp. float_answers are those of an
// x86-64 host (SSE: IEEE 754, to the nearest): every operation has one right result here, with no NaN, infinity or denormal.
#include <stdint.h>

#define FLOAT_OPS 6
static const char *const float_names[FLOAT_OPS] = {"add", "sub", "mul", "div", "int conversions", "compare"};

#if defined(__femtorv__) && defined(__riscv_flen)
// FemtoRV's petitbateau rounds toward zero and does not round division exactly: what gcc's firmware gets there. add, sub, mul
// and div are the host's too, rounded toward zero; the conversions differ from that in some result.
static const uint32_t float_answers[FLOAT_OPS] = {0x307e7679u, 0xc2aa969cu, 0x48391b11u, 0xfd791e79u, 0x409058eau, 0xbd53f6d7u};
#else
static const uint32_t float_answers[FLOAT_OPS] = {0x01ecd6c4u, 0x75b5e040u, 0x20f9f7b9u, 0x4d682c00u, 0x288e9d13u, 0xbd53f6d7u};
#endif

__attribute__((noinline)) static void float_ops(uint32_t *hash) {
  uint32_t state = 0x12345678;
  for (int k = 0; k < FLOAT_OPS; k++) hash[k] = 2166136261u;
  for (int i = 0; i < 2000; i++) {
    float v[2];
    for (int j = 0; j < 2; j++) {
      state ^= state << 13, state ^= state >> 17, state ^= state << 5;
      // exponents of 2^-20 to 2^20: no result overflows or goes below the normal numbers
      union { uint32_t u; float f; } x;
      x.u = (state & 0x807fffffu) | ((107u + state % 41) << 23);
      v[j] = x.f;
    }
    const float a = v[0], b = v[1];
    const float r[4] = {a + b, a - b, a * b, a / b};
    for (int k = 0; k < 4; k++) {
      union { float f; uint32_t u; } x;
      x.f = r[k];
      hash[k] = (hash[k] ^ x.u) * 16777619u;
    }
    union { float f; uint32_t u; } back;
    back.f = (float)(int32_t)state + (float)state;
    hash[4] = (hash[4] ^ back.u ^ (uint32_t)(int32_t)a ^ (uint32_t)(b < 0 ? 0u : (uint32_t)b)) * 16777619u;
    hash[5] = (hash[5] ^ (uint32_t)((a < b) | (a <= b) << 1 | (a == a) << 2 | (a > b) << 3)) * 16777619u;
  }
}
