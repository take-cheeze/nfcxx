// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// fputs on a fopencookie FILE whose write callback deletes the object: stdio on a FILE is denied.
#include <cstdio>
struct A { int v = 7; int go(FILE* f); };
int A::go(FILE* fp) { auto f = [this]() { return v; }; fputs("x", fp); fflush(fp); return f(); }
