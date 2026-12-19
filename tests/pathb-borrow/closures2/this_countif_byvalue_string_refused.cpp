// EXIT: 3
// DIAG: refused:
// count_if with a by-value string parameter.
#include <vector>
#include <string>
#include <algorithm>
struct A { int v = 7; int go(std::vector<std::string>& vec); };
int A::go(std::vector<std::string>& vec) {
  auto f = [this]() { return v; };
  int n = 0;
  std::count_if(vec.begin(), vec.end(), [](std::string s) { return s.size() > 3; });
  return f() + n;
}
