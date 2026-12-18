// EXIT: 1
// DIAG: loan-conflict
// The same, read: operator bool uses the pointer after resize().
#include <vector>
int main() {
  std::vector<bool> v(4, false);
  auto r = v[0];
  v.resize(100000);
  bool b = r;
  return b;
}
