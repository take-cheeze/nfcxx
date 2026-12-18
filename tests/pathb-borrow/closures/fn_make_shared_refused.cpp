// EXIT: 3
// DIAG: a std::function that holds references of this frame reaches a call that may keep it
// A loan-carrying function copied into a shared_ptr.
#include <functional>
#include <memory>
int main() {
  int x = 1;
  std::function<int()> f = [&x] { return x; };
  auto p = std::make_shared<std::function<int()>>(f);
  return (*p)();
}
