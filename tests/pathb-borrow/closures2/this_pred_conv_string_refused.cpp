// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// find_if over vector<const char*> with a closure taking const std::string&: the wrapper builds a temporary string (allocates).
#include <vector>
#include <string>
#include <algorithm>
struct A { int v = 7; int go(std::vector<const char*>& vp); };
int A::go(std::vector<const char*>& vp) {
  auto f = [this]() { return v; };
  auto it = std::find_if(vp.begin(), vp.end(), [this](const std::string& s) { return (int)s.size() > v; });
  return f() + (it == vp.end());
}
