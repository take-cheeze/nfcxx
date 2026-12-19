// EXIT: 1
// DIAG: contract-not-closed
// A program header names itself /usr/include/stdlib.h by a linemarker: the physical file decides, so its abs is not libc's.
#include "sysh/lm_abs.h"
int A::go(int k) { auto f = [this] { return v; }; int r = abs(k); return r + f(); }
