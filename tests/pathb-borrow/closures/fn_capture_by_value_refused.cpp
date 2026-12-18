// EXIT: 3
// DIAG: a std::function that holds references of this frame reaches a call that may keep it
// A loan-carrying function captured by value in another closure, which a second std::function would keep.
#include <functional>
int main() {
  int x = 1;
  std::function<int()> f = [&x] { return x; };
  std::function<int()> g = [f] { return f(); };
  return g();
}
