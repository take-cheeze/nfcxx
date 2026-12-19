// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// std::fill over vector<std::string>: string assignment reallocates through a replaceable operator new.
#include <vector>
#include <string>
#include <algorithm>
struct A { int v = 7; int go(std::vector<std::string>& vec, const std::string& s); };
int A::go(std::vector<std::string>& vec, const std::string& s) {
  auto f = [this]() { return v; };
  std::fill(vec.begin(), vec.end(), s);
  return f();
}
