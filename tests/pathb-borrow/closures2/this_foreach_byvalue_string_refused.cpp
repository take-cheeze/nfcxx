// EXIT: 3
// DIAG: refused:
// for_each with a closure taking a std::string by value: the copy happens in the library, through a replaceable operator new.
#include <vector>
#include <string>
#include <algorithm>
struct A { int v = 7; int go(std::vector<std::string>& vec); };
int A::go(std::vector<std::string>& vec) {
  auto f = [this]() { return v; };
  int n = 0;
  std::for_each(vec.begin(), vec.end(), [&n](std::string s) { n += (int)s.size(); });
  return f() + n;
}
