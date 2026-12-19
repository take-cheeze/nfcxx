// EXIT: 3
// DIAG: a std::function that holds references of this frame reaches a call that may keep it
// A closure that holds references converted to a by-value std::function parameter.
#include <functional>
static int run(std::function<int()> f) { return f(); }
int main() {
  int x = 1;
  return run([&x] { return x; });
}
