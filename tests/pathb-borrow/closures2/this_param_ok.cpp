// EXIT: 0
// DIAG: ok: local lifetime checks passed
// The closure writes the object while the algorithm walks another vector that cannot be the object.
#include <algorithm>
#include <vector>
struct S {
  int total = 0;
  void go(const std::vector<int>& in) { std::for_each(in.begin(), in.end(), [this](int x) { total += x; }); }
};
int main() {
  S s;
  std::vector<int> a;
  a.push_back(1);
  s.go(a);
  return s.total;
}
