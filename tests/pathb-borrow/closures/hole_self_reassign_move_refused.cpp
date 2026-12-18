// EXIT: 3
// DIAG: a std::function is written by a closure that is called through a std::function
// The same through a move assignment from another function.
#include <functional>
int main() {
  int a = 1, b = 2, c = 3;
  std::function<int()> f, h = [] { return 0; };
  f = [&] { f = std::move(h); return a + b + c; };
  return f() - 6;
}
