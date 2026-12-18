// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A struct element's operator== is program code the library would call unseen: not described.
#include <algorithm>
#include <vector>
struct Q {
  int a;
  bool operator==(const Q &o) const { return a == o.a; }
};
static int f() {
  std::vector<Q> v(3);
  return (int)std::count(v.begin(), v.end(), Q{1});
}
int main() { return f(); }
