// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// The same for a const std::function& parameter.
#include <functional>
struct A { int v = 7; int go(const std::function<void()>& fn); };
int A::go(const std::function<void()>& fn) {
  auto f = [this]() { return v; };
  fn();
  return f();
}
