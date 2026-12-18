// EXIT: 0
// DIAG: ok: local lifetime checks passed
// The same capture in a std::function that does not leave the frame: the object holds the local's address while the frame lives
// ("Loan-carrying closures"; fixtures in tests/pathb-borrow/closures/).
#include <functional>
static int f() {
  int x = 5;
  std::function<int()> g = [&]() { return x; };
  return g();
}
int main() { return f(); }
