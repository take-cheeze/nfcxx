// EXIT: 3
// DIAG: a std::function that holds references of this frame reaches a call that may keep it
// The function handed to a callee that may keep it.
#include <functional>
static int run(const std::function<int()> &f) { return f(); }
int main() {
  int x = 1;
  std::function<int()> f = [&x] { return x; };
  return run(f);
}
