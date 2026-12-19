// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A std::function over a [this] closure that stays in the member function; the member it reads is written before the call.
#include <functional>
struct C {
  int v = 1;
  int run() { std::function<int()> f = [this]() { return v; }; v = 5; return f(); }
};
int main() {
  C c;
  return c.run();
}
