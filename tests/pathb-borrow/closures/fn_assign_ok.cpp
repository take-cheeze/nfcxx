// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A default-constructed std::function assigned a closure that writes a captured counter.
#include <functional>
int main() {
  int n = 0;
  std::function<void()> inc;
  inc = [&n] { n++; };
  inc();
  inc();
  return n;
}
