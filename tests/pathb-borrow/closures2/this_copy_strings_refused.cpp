// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// std::copy between vector<std::string>: the same.
#include <vector>
#include <string>
#include <algorithm>
struct A { int v = 7; int go(std::vector<std::string>& a, std::vector<std::string>& b); };
int A::go(std::vector<std::string>& a, std::vector<std::string>& b) {
  auto f = [this]() { return v; };
  std::copy(a.begin(), a.end(), b.begin());
  return f();
}
