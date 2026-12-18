// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
// A unique_ptr of a local's address never exists: the constructor from a pointer takes external memory only.
#include <memory>
#include <vector>
static int f() {
  int x = 1;
  std::vector<std::unique_ptr<int>> v;
  v.push_back(std::unique_ptr<int>(&x));
  return x;
}
int main() { return f(); }
