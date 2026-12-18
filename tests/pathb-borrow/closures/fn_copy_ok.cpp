// EXIT: 0
// DIAG: ok: local lifetime checks passed
// Copies and assignments of a loan-carrying std::function in the same frame carry the captured places.
#include <functional>
int main() {
  int x = 1;
  std::function<int()> f = [&] { return x; };
  std::function<int()> g = f;
  std::function<int()> h;
  h = g;
  return g() + h();
}
