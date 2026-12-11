// EXPECT: 42
// GCC: union_offset_abi_gcc.c
// a struct with a 1-aligned union at offset 2 (union_offset_abi.h), returned and passed by value between this backend's
// code and gcc's: the union's bytes are described with leaves aligned where they land
// X86-ONLY: the classes are System V x86-64's
#include "union_offset_abi.h"
struct UoP uo_mk(uint8_t s) { struct UoP p = { s, (uint8_t)(s + 1), { { 3, 4, 5, 6 } }, 0 }; return p; }
int uo_sum(struct UoP p) { return p.x + p.y + p.k.f.a + p.k.f.b + p.k.f.c + p.k.f.d + (p.fn == 0); }
int main(void) {
  int a = uo_sum_gcc(uo_mk(10)), b = uo_sum(uo_mk_gcc(10)), c = uo_sum(uo_mk(1));
  return a == 40 && b == 40 && c == 22 ? 42 : 1;
}
