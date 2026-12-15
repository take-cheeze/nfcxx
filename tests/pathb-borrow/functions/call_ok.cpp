// EXIT: 0
// Calling, copying, assigning and destroying a std::function that arrived from the caller. The function holds a callable
// that the checked code did not build (its constructor from a callable has no contract), so nothing local is captured.
#include <functional>
int apply(const std::function<int(int)> &f, int x) {
  std::function<int(int)> g(f);
  std::function<int(int)> h;
  h = g;
  return f(x) + g(x) + h(x);
}
void each(std::function<void(int, double)> cb, int n) {
  for (int i = 0; i < n; ++i) cb(i, 1.5);
}
