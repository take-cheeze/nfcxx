// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// memcpy over a local std::function (an escaped address): the callable is no longer one the frame made.
#include <functional>
#include <cstring>
#include <vector>
#include <string>
struct A { int v = 7; std::function<void()> cb; int go(); };
extern std::function<void()> gp; extern void (*gfp)();

int A::go() {
  auto f = [this]() { return v; };
  int r = 0;
  std::function<void()> h = [&r]{ r++; }; std::memcpy((void*)&h, (void*)&gp, sizeof h); h();
  return f() + r;
}
