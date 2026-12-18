// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A captured this is a reference member bound to the object (see closures2/ for the cases that must still be refused).
#include <algorithm>
#include <vector>
struct S {
  std::vector<int> v;
  int k = 1;
  void go() { std::sort(v.begin(), v.end(), [this](int a, int b) { return a * k < b * k; }); }
};
int main() {
  S s;
  s.v.push_back(1);
  s.go();
  return s.v[0];
}
