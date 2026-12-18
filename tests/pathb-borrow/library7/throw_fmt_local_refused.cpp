// EXIT: 3
// DIAG: refused: variadic pointer argument may name local storage
// The tail of libstdc++'s printf-style thrower is checked as printf's: a pointer to a local is refused.
#include <bits/functexcept.h>
static int f() {
  int x = 1;
  std::__throw_out_of_range_fmt("%p", &x);
  return 0;
}
int main() { return f(); }
