// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
// reset(p) takes ownership of p and deletes it later, so p must be memory no local owns: the address of a local is refused.
#include <memory>
static int f() {
  int x = 3;
  std::unique_ptr<int> p;
  p.reset(&x);
  return *p;
}
int main() { return f() > 100 ? 1 : 0; }
