// EXIT: 1
// DIAG: uninitialized: x
// An uninitialized read on the path before the noreturn call is still reported.
#include <stdexcept>
#include <string>
[[noreturn]] void fail(const std::string &what) { throw std::runtime_error(what); }
int g(int k) {
  int x;
  if (k) { int y = x; fail("a"); (void)y; }
  return 0;
}
