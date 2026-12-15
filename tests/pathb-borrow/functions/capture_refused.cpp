// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A std::function built from a lambda that captures a local by reference: the constructor keeps the callable, which
// holds the local's address, so it has no contract and the call is refused.
#include <functional>
int main() {
  int x = 1;
  std::function<int()> f = [&x] { return x; };
  return f();
}
