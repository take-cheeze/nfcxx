// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// try/catch of a type whose destructor frees the object: the exception runtime runs it in __cxa_end_catch.
extern void* gp;
#include <cstdlib>
struct E { int x; E(int a):x(a){} ~E() { free(gp); } };
struct A { int v = 7; int go(); };
int A::go() {
  auto f = [this]() { return v; };
  try { throw E(1); } catch (E&) { }
  return f();
}
