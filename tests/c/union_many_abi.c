// EXPECT: 42
// GCC: union_many_abi_gcc.c
// a 16-byte union of many members (union_many_abi.h) returned and passed by value between this backend's code and
// gcc's: its eightbytes' classes are merged member by member
// X86-ONLY: the classes are System V x86-64's
#include "union_many_abi.h"
static union UmU mk(int v) { union UmU u; int i; for (i = 0; i < 16; i++) u.name[i] = (char)(v + i); return u; }
static int get(union UmU u) { return u.name[0] + u.name[15]; }
int main(void) { return um_get_gcc(mk(5)) == 25 && get(um_mk_gcc(6)) == 27 ? 42 : 1; }
