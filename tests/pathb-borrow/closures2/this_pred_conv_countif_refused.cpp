// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// count_if over vector<const char*> with a const std::string& parameter.
#include <vector>
#include <string>
#include <algorithm>
#include <functional>
struct A { int v = 7; int go(std::vector<const char*>& vp); };
int A::go(std::vector<const char*>& vp) {
  auto f = [this]() { return v; };
  int r = 0;
  r = (int)std::count_if(vp.begin(), vp.end(), [this](const std::string& s) { return (int)s.size() > v; });
  return f() + r;
}
