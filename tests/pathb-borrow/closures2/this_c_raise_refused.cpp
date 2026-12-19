// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// raise(SIGUSR1) runs a signal handler that deletes the object: C functions are denied unless callback-free.
#include <csignal>
#include <cstdio>
struct A { int v = 7; int go(); };
int A::go() { auto f = [this]() { return v; }; raise(SIGUSR1); return f(); }
