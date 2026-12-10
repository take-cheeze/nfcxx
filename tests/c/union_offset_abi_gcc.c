/* compiled by the host gcc for union_offset_abi.c */
#include "union_offset_abi.h"
struct UoP uo_mk_gcc(uint8_t s) { struct UoP p = { s, (uint8_t)(s + 1), { { 3, 4, 5, 6 } }, 0 }; return p; }
int uo_sum_gcc(struct UoP p) { return p.x + p.y + p.k.f.a + p.k.f.b + p.k.f.c + p.k.f.d + (p.fn == 0); }
