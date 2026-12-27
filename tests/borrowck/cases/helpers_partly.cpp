// What a helper's summary may not say: its callers stay partly checked, and none is taken as checked whole.
#include "helpers.h"
// A pointer in the argument names a local: walk's argument is external memory only.
int p_local() { Obj a{1, nullptr}, b{2, &a}; return walk(&b); }
// Outside of the argument's own pointers, the same.
int p_held() { Obj a{1, nullptr}; Value v; v.tag = 1; v.o = &a; return is_kind(v, 1); }
