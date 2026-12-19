// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// The same through another return type.
#include <functional>
struct A { int v = 7; int go(); };
struct Foo { Foo(int); int x; };
int A::go() {
  std::function<Foo()> h = [this]() -> int { return v; };
  Foo x = h();
  return v + x.x;
}
