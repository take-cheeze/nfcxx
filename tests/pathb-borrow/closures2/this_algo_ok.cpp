// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A [this] comparator and a [this] predicate of library algorithms: the captured this is a reference member bound to the object the caller keeps.
#include <algorithm>
#include <vector>
struct S {
  std::vector<int> v;
  int k = 1;
  int lim = 3;
  void go() { std::sort(v.begin(), v.end(), [this](int a, int b) { return a * k < b * k; }); }
  int big() const { return (int)std::count_if(v.begin(), v.end(), [this](int x) { return x > lim; }); }
};
int main() {
  S s;
  s.v.push_back(5);
  s.v.push_back(1);
  s.go();
  return s.big();
}
