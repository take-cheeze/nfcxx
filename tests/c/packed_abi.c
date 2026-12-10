// EXPECT: 42
// GCC: packed_abi_gcc.c
// a packed struct with an unaligned member (packed_abi.h) returned and passed by value between this backend's code
// and gcc's: it is MEMORY class, as gcc passes it
// X86-ONLY: the classes are System V x86-64's
#include "packed_abi.h"
static struct PkEv mk(unsigned e, unsigned long long d) { struct PkEv v; v.events = e; v.data = d; return v; }
static unsigned long long sum(struct PkEv v) { return v.events + v.data; }
int main(void) {
  unsigned long long a = pk_sum_gcc(mk(2, 10)), b = sum(pk_mk_gcc(3, 0x100000000ull + 17));
  return a == 12 && b == 0x100000000ull + 20 ? 42 : 1;
}
