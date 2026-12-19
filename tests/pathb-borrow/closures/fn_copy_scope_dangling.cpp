// EXIT: 1
// DIAG: use-after-scope
// A copy of the function made in an inner scope carries the captured place out of it.
#include <functional>
int main() {
  std::function<int()> g;
  {
    int x = 1;
    std::function<int()> f = [&x] { return x; };
    g = f;
  }
  return g();
}
