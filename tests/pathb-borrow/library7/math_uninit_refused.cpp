// EXIT: 1
// DIAG: uninitialized
// The argument of a math function is a value read at the call: an uninitialized one is reported.
#include <cmath>
static double f() {
  double x;
  return std::sqrt(x);
}
int main() { return (int)f(); }
