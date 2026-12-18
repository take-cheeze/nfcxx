// EXIT: 3
// DIAG: a std::function built from a closure that holds references needs one known local place
// A std::function built from a lambda that captures a local by reference holds its address, so it may not be the function's
// result: the closure is built straight into the caller's buffer (docs/notes/pathb-borrowck.md, "Loan-carrying closures").
#include <functional>
std::function<int()> make() {
  int x = 1;
  return [&x] { return x; };
}
int main() { return make()(); }
