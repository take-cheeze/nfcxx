// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
// A local atomic is still refused: its address is not external memory.
#include <atomic>
static int f() {
  std::atomic<char> c{1};
  c.store(2);
  return c.load();
}
int main() { return f(); }
