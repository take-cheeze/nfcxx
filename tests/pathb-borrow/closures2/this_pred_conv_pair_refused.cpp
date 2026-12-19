// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// vector<pair<std::string,int>> with a const pair<const std::string,int>& parameter: a pair conversion is built.
#include <vector>
#include <string>
#include <utility>
#include <algorithm>
struct A { int v = 7; int go(std::vector<std::pair<std::string, int>>& m); };
int A::go(std::vector<std::pair<std::string, int>>& m) {
  auto f = [this]() { return v; };
  int c = (int)std::count_if(m.begin(), m.end(), [this](const std::pair<const std::string, int>& p) { return p.second > v; });
  return f() + c;
}
