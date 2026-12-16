// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
// The callable is code this frame did not build and may keep the address it is given: a local vector is not passed.
#include <functional>
#include <vector>
static bool local(const std::function<bool(const std::vector<int> &, int)> &f) {
  std::vector<int> v;
  v.push_back(1);
  return f(v, 1);
}
int main() {
  std::function<bool(const std::vector<int> &, int)> h;
  return local(h);
}
