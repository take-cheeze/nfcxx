// EXIT: 1
// DIAG: use-after-scope
// A move of the function carries the captured place.
#include <functional>
int main() {
  std::function<int()> f;
  {
    int x = 1;
    f = [&] { return x; };
  }
  std::function<int()> g = std::move(f);
  return g();
}
