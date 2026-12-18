// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// __throw_out_of_range_fmt has no contract (pointer tail case).
#include <bits/functexcept.h>
static int f() {
  int x = 1;
  std::__throw_out_of_range_fmt("%p", &x);
  return 0;
}
int main() { return f(); }
