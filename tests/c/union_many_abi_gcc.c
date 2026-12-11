/* compiled by the host gcc for union_many_abi.c */
#include "union_many_abi.h"
union UmU um_mk_gcc(int v) { union UmU u; int i; for (i = 0; i < 16; i++) u.name[i] = (char)(v + i); return u; }
int um_get_gcc(union UmU u) { return u.name[0] + u.name[15]; }
