// EXIT: 3
// DIAG: refused: a pointer kept by a call may hold a local address
// A vector of pointers is not plain: moving one into another vector keeps pointers that may name a local.
#include <utility>
#include <vector>
static int f() {
  int x = 1;
  std::vector<std::vector<int *>> vv;
  std::vector<int *> t;
  t.push_back(&x);
  vv.push_back(std::move(t));
  return *vv[0][0];
}
int main() { return f(); }
