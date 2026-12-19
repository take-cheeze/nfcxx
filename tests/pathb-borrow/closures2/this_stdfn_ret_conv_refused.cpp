// EXIT: 3
// DIAG: refused:
// A result converted to a class type inside the invoker.
#include <functional>
#include <string>
struct A { int v = 7; int go(); };
int A::go() {
  int w = 0;
  std::function<std::string()> h = [this,&w]() -> const char* { return "a long string over sixteen chars"; };
  std::string s = h();
  return v + (int)s.size();
}
