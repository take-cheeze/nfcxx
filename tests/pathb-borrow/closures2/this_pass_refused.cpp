// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A std::function holding this handed to a first-party callee that could keep it.
#include <functional>
static int run(const std::function<int()>& f) { return f(); }
struct C {
  int v = 1;
  int go() { std::function<int()> f = [this]() { return v; }; return run(f); }
};
int main() {
  C c;
  return c.go();
}
