// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A std::function built from a lambda that captures locals by reference, in a local that stays in its frame: calls reach the captured places.
#include <functional>
#include <vector>
int main() {
  std::vector<int> v;
  int base = 2;
  std::function<void(int)> f = [&](int x) { v.push_back(x + base); };
  f(1);
  f(2);
  return (int)v.size();
}
