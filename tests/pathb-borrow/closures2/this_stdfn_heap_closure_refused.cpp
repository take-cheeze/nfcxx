// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// A closure larger than the 16-byte buffer is stored on the heap by libstdc++: the constructor calls a replaceable operator new.
#include <functional>
#include <cstring>
#include <vector>
#include <string>
struct A { int v = 7; std::function<void()> cb; int go(); };
extern std::function<void()> gp; extern void (*gfp)();

int A::go() {
  auto f = [this]() { return v; };
  int r = 0;
  int a=1,b=2,c=3; std::function<void()> h = [a,b,c,&r]{ r += a+b+c; }; h();
  return f() + r;
}
