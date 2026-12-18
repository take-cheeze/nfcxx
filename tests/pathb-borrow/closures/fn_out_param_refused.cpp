// EXIT: 3
// DIAG: a std::function built from a closure that holds references needs one known local place
// A closure that holds references assigned to an out parameter.
#include <functional>
void set(std::function<int()> &out) {
  int x = 1;
  out = [&x] { return x; };
}
int main() {
  std::function<int()> f;
  set(f);
  return f();
}
