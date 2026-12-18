// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// std::function<int(int)> over a closure taking const Foo&: Foo(int) is a converting constructor of the program.
#include <functional>
struct A { int v = 7; int go(); };
struct Foo { Foo(int); int x; };
int A::go() {
  std::function<int(int)> h = [this](const Foo&){ return v; };
  return h(3);
}
