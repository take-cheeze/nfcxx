// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// std::default_delete::operator() calls operator delete.
#include <vector>
#include <string>
#include <memory>
#include <functional>
struct A { int v = 7; int go(int* p, const std::string& s); };
int A::go(int* p, const std::string& s) {
  auto f = [this]() { return v; };
  std::default_delete<int>()(p);
  return f();
}
