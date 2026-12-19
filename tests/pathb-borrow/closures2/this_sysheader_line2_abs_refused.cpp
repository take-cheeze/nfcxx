// EXIT: 1
// DIAG: contract-not-closed
// A program header names itself /usr/include/stdlib.h by a #line (with the pragma in the other order for line2): the physical file decides, so its abs is not libc's.
#include "sysh/line_abs2.h"
int A::go(int k) { auto f = [this] { return v; }; int r = abs(k); return r + f(); }
