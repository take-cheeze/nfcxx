// EXIT: 3
// DIAG: a std::function that holds references of this frame is copied where the checker cannot follow it
// Storing a loan-carrying function in a global.
#include <functional>
std::function<int()> g;
int main() {
  int x = 1;
  std::function<int()> f = [&x] { return x; };
  g = f;
  return g();
}
