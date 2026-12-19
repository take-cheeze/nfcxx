// EXIT: 3
// DIAG: refused: overlapping mutating call arguments require an aliasing contract
// The closure writes this while the algorithm walks the vector of another object, which is the same object: the caller passes it twice.
#include <algorithm>
#include <vector>
struct S {
  std::vector<int> v;
  int cnt = 0;
  void go(S& o) { std::for_each(o.v.begin(), o.v.end(), [this](int x) { cnt += x; }); }
};
int main() {
  S s;
  s.v.push_back(1);
  s.go(s);
  return s.cnt;
}
