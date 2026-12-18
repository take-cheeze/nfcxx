// EXIT: 3
// DIAG: refused: overlapping mutating call arguments require an aliasing contract
// f holds a bit iterator of `a` and resizes `b`: called with one vector twice the iterator dangles. A deref counts as an access of the vector behind the pointer.
#include <vector>
static void f(std::vector<bool> &a, std::vector<bool> &b) {
  auto it = a.begin();
  b.resize(100000, true);
  *it = true;
}
int main() {
  std::vector<bool> v;
  v.assign(4, false);
  f(v, v);
  return 0;
}
