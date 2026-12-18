// EXIT: 0
// DIAG: ok: local lifetime checks passed
// The closure parameter is the element type itself (const int& over vector<int>): no temporary is built.
#include <algorithm>
#include <vector>
struct A {
  int v = 7;
  int go(std::vector<int>& vec) {
    auto f = [this]() { return v; };
    auto it = std::find_if(vec.begin(), vec.end(), [this](const int& x) { return x > v; });
    return f() + (it == vec.end());
  }
};
int main() {
  A a;
  std::vector<int> vec;
  vec.push_back(9);
  return a.go(vec);
}
