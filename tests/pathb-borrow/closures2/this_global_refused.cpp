// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A std::function holding this stored in a global.
#include <functional>
std::function<int()> g;
struct C {
  int v = 1;
  void arm() { g = [this]() { return v; }; }
};
int main() {
  C c;
  c.arm();
  return g();
}
