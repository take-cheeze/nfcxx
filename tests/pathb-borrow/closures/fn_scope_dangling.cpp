// EXIT: 1
// DIAG: use-after-scope
// The captured local ended before the call.
#include <functional>
int main() {
  std::function<int()> f;
  {
    int x = 5;
    f = [&x] { return x; };
  }
  return f();
}
