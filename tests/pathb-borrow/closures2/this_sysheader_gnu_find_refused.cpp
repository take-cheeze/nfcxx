// EXIT: 3
// DIAG: a function that holds a closure over this
// A program header with #pragma GCC system_header defines __gnu_cxx::find, whose body deletes the object: not a library function (user-system), so judged by its body.
#include "sysh/gnu_find.h"
int A::go(int k) { auto f = [this] { return v; }; int r = __gnu_cxx::find(k); return r + f(); }
