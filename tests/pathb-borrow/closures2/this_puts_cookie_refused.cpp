// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// puts on a stdout that was replaced by an fopencookie stream: stdio writes are not on the callback-free list.
#include <cstdio>
struct A { int v = 7; int go(); };
int A::go() { auto f = [this]() { return v; }; puts("x"); return f(); }
