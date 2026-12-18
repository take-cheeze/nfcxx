// EXIT: 3
// DIAG: calls require lifetime/effect contracts
// A captured pointer is not a reference member: the constructor from the closure keeps no contract.
#include <functional>
int main() {
  int x = 1;
  int *p = &x;
  std::function<int()> f = [p] { return *p; };
  return f();
}
