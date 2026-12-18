// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// std::fill over vector<pair<int, vector<int>>>: the pair holds a vector, so assignment reallocates.
#include <algorithm>
#include <utility>
#include <vector>
struct A { int v = 7; int go(std::vector<std::pair<int, std::vector<int>>>& vec); };
int A::go(std::vector<std::pair<int, std::vector<int>>>& vec) {
  auto f = [this]() { return v; };
  std::fill(vec.begin(), vec.end(), vec[0]);
  return f();
}
