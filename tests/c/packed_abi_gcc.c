/* compiled by the host gcc for packed_abi.c */
#include "packed_abi.h"
struct PkEv pk_mk_gcc(unsigned e, unsigned long long d) { struct PkEv v; v.events = e; v.data = d; return v; }
unsigned long long pk_sum_gcc(struct PkEv v) { return v.events + v.data; }
