// EXIT: 1
// DIAG: contract-not-closed
// A program header with #pragma GCC system_header defines extern "C" abs, whose body deletes the object: judged by its body, not by the libc name (the same code without the pragma is refused the same way).
#include "sysh/c_abs.h"
int A::go(int k) { auto f = [this] { return v; }; int r = abs(k); return r + f(); }
