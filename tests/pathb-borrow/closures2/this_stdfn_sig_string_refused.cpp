// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// std::function<int(const char*)> over a closure taking const std::string&: the invoker builds a temporary string (allocates).
#include <functional>
#include <string>
struct A { int v = 7; int go(); };
int A::go() {
  std::function<int(const char*)> h = [this](const std::string&){ return v; };
  return h("a long string over sixteen chars");
}
