// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
// The aliasing constructor stores its pointer as is and get() returns it as external memory, so it takes external memory only.
#include <memory>
static int *f() {
  std::shared_ptr<int> o(new int(1));
  int x = 3;
  std::shared_ptr<int> p(o, &x);
  return p.get();
}
int main() { return *f(); }
