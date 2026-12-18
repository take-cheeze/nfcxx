// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A std::function holding this stored in a member of the object: the object may be copied or moved, so the closure would name the old one.
#include <functional>
struct C {
  int v = 1;
  std::function<int()> cb;
  void arm() { cb = [this]() { return v; }; }
};
int main() {
  C c;
  c.arm();
  return c.cb();
}
