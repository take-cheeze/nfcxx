// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// A std::function member called in a frame with a closure over this: its callable may have been set in another unit and delete the object.
#include <functional>
struct A { int v = 7; std::function<void()> cb; int go(); };
int A::go() {
  auto f = [this]() { return v; };
  cb();
  return f();
}
