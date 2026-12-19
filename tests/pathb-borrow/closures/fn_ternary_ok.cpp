// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A conditional between two loan-carrying functions copies one.
#include <functional>
int main(int argc, char **) {
  int x = 1, y = 2;
  std::function<int()> f = [&x] { return x; };
  std::function<int()> g = [&y] { return y; };
  return (argc > 1 ? f : g)();
}
