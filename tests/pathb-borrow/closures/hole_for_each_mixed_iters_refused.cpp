// EXIT: 3
// DIAG: range is not tied to one object
// The range of an algorithm that calls a closure is begin() and end() of two containers.
#include <algorithm>
#include <vector>
int main() {
  std::vector<int> v, w;
  v.push_back(3);
  w.push_back(1);
  int s = 0;
  std::for_each(v.begin(), w.end(), [&](int x) { s += x; });
  return s;
}
