// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// The same with a longer string argument.
#include <functional>
#include <string>
struct A { int v = 7; int go(); };
int A::go() {
  std::function<int(const char*)> h = [this](const std::string&){ return 1; };
  int r = h("a long string over sixteen chars");
  return v + r;
}
