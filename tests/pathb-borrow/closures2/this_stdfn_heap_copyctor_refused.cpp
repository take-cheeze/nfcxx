// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// A closure with a captured class that has a copy constructor is not stored in the buffer.
#include <functional>
#include <cstring>
#include <vector>
#include <string>
struct A { int v = 7; std::function<void()> cb; int go(); };
extern std::function<void()> gp; extern void (*gfp)();

int A::go() {
  auto f = [this]() { return v; };
  int r = 0;
  struct S { S(){} S(const S&){} int x=0; }; S s; std::function<void()> h = [s,&r]{ r++; }; h();
  return f() + r;
}
