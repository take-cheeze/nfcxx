// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// The closure grows the vector the algorithm walks (a heap-use-after-free under AddressSanitizer).
#include <algorithm>
#include <vector>
struct S {
  std::vector<int> v;
  void go() { std::for_each(v.begin(), v.end(), [this](int x) { v.push_back(x); }); }
};
int main() {
  S s;
  s.v.push_back(1);
  s.go();
  return s.v[0];
}
