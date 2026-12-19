// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// std::fill over vector<vector<int>> copy-assigns (reallocates): nested containers are named by back-references.
#include <vector>
#include <algorithm>
void extern_fn(unsigned long);
struct A { int v = 7; int go(std::vector<std::vector<int>>& vec); };
int A::go(std::vector<std::vector<int>>& vec) {
  auto f = [this]() { return v; };
  std::fill(vec.begin(), vec.end(), vec[0]);
  return f();
}
