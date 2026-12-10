// EXPECT: 3
// A function the unit defines under a `__builtin_` name is the unit's own (mrustc's C defines __builtin_ctz64 and
// __builtin_clz64): a call of it must not become a call of `ctz64`, which nothing defines.
#include <stdint.h>
static inline uint64_t __builtin_ctz64(uint64_t v) {
  return ((v & 0xFFFFFFFF) == 0 ? __builtin_ctz(v >> 32) + 32 : __builtin_ctz(v));
}
static inline uint64_t __builtin_clz64(uint64_t v) {
  return ((v >> 32) != 0 ? __builtin_clz(v >> 32) : 32 + __builtin_clz(v));
}
int main(void) {
  if (__builtin_clz64(1) != 63 || __builtin_ctz64(1ull << 40) != 40) return 1;
  return (int)__builtin_ctz64(8);
}
