// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// std::map::operator[] inserts a node (allocates): operator[] is only for sequences.
#include <map>
#include <unordered_map>
#include <string>
#include <vector>
#include <algorithm>
struct A { int v = 7; int go(std::map<int,int>& m, std::unordered_map<int,int>& u, std::vector<std::string>& vec); };
int A::go(std::map<int,int>& m, std::unordered_map<int,int>& u, std::vector<std::string>& vec) {
  auto f = [this]() { return v; };
  m[5] = 1;
  return f();
}
