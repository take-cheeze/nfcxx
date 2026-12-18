// EXIT: 3
// DIAG: calls require lifetime/effect contracts
// A captured this is a pointer the closure's body loads, not a reference member: the call keeps no contract.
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
