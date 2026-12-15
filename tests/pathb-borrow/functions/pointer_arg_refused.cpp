// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// Calling a std::function with a pointer or reference argument is not described: the callable may keep the address.
#include <functional>
int call(const std::function<int(int *)> &f) {
  int x = 1;
  return f(&x);
}
