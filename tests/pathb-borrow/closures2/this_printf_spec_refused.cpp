// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// printf with register_printf_specifier calls program code: the printf family is not on the callback-free list.
#include <cstdio>
struct A { int v = 7; int go(); };
int A::go() { auto f = [this]() { return v; }; printf("%Y\n", 1); return f(); }
