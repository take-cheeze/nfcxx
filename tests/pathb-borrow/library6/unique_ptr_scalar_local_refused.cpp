// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
// unique_ptr<int>(&local): the constructor's mangling has `Pi` where a class has `PS0_`; the contract now names only the `P`, so a scalar
// pointee is refused too (it was accepted before the sixth batch, and so was a vector of such pointers).
#include <memory>
static int f() {
  int x = 1;
  std::unique_ptr<int> p(&x);
  return *p;
}
int main() { return f(); }
