// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// The closure writes a member of the object whose vector is walked: the object is one region, so the write is refused (conservative).
#include <algorithm>
#include <vector>
struct S {
  std::vector<int> v;
  int total = 0;
  void go() { std::for_each(v.begin(), v.end(), [this](int x) { total += x; }); }
};
int main() {
  S s;
  s.v.push_back(1);
  s.go();
  return s.total;
}
