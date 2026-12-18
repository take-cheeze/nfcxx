// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// The converted temporary's destructor runs after the call, inside the invoker.
#include <functional>
struct A { int v = 7; int go(); };
struct Foo { Foo(int a):x(a){} ~Foo(); int x; };
int A::go() {
  std::function<void(int)> h = [](const Foo&){ };
  auto f = [this]{ return v; };
  h(3);
  return f();
}
