// EXIT: 0
// DIAG: ok: local lifetime checks passed
// Assignment from a lambda that captures a local by reference: the object holds the local's address ("Loan-carrying closures"); it stays in the frame.
#include <functional>
static int f() {
  std::function<int()> g;
  int x = 5;
  g = [&x]() { return x; };
  return g();
}
int main() { return f(); }
