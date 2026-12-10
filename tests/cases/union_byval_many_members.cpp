// EXPECT: 0
// A 16-byte union passed and returned by value whose members together have more scalars than one aggregate may (dn2cpp's
// explicit-layout structs: a byte array overlaid with a padded struct per field). Its eightbytes are both INTEGER, so it
// travels in two general registers, as with GCC; Path B used to refuse the shape ("too many members").
#include <stdint.h>
struct W {
  union {
    uint8_t pad[16];
    int8_t s8;
    struct { uint8_t p16[2]; int16_t s16; };
    struct { uint8_t p32[4]; int32_t s32; };
    struct { uint8_t p64[8]; int64_t s64; };
    struct { uint8_t q64[8]; uint64_t u64; };
  };
};
__attribute__((noinline)) bool eq(W a, W b) { return a.s32 == b.s32 && a.s64 == b.s64 && a.s8 == b.s8; }
__attribute__((noinline)) W make(int32_t x, int64_t y) { W w{}; w.s32 = x; w.s64 = y; w.s8 = 7; return w; }
int main() {
  W a = make(5, -9), b = make(5, -9), c = make(5, 9);
  if (!eq(a, b) || eq(a, c)) return 1;
  return a.s32 == 5 && a.s64 == -9 && a.pad[0] == 7 ? 0 : 2;
}
