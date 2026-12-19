// EXIT: 3
// DIAG: a std::function built from a closure that holds references needs one known local place
// A closure that holds references assigned straight to a global.
#include <functional>
std::function<int()> g;
int main() {
  int x = 1;
  g = [&x] { return x; };
  return g();
}
