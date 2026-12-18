// EXIT: 3
// DIAG: refused: 
// A deleter with state (here a pointer) can hold a local address: the unique_ptr is not a single pointer, and pushing it is not described.
#include <memory>
#include <vector>
struct D {
  int *where;
  void operator()(int *p) const { (void)where; delete p; }
};
static int f() {
  int slot = 0;
  std::vector<std::unique_ptr<int, D>> v;
  v.push_back(std::unique_ptr<int, D>(new int(1), D{&slot}));
  return slot;
}
int main() { return f(); }
