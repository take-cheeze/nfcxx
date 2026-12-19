// EXIT: 1
// DIAG: use-after-scope
// The captured local is a loop body's: the last function assigned refers to an ended iteration.
#include <functional>
int main() {
  std::function<int()> f;
  for (int i = 0; i < 3; i++) {
    int x = i;
    f = [&x] { return x; };
  }
  return f();
}
