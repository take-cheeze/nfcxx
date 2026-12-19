// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
// Calling a std::function with a pointer or reference argument is described only for external memory: the callable may keep
// the address, so a local's is refused.
#include <functional>
int call(const std::function<int(int *)> &f) {
  int x = 1;
  return f(&x);
}
