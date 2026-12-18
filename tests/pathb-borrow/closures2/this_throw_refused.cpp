// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A std::function holding this thrown as an exception object.
#include <functional>
struct C {
  int v = 1;
  void arm() { throw std::function<int()>([this]() { return v; }); }
};
int main() {
  C c;
  try {
    c.arm();
  } catch (std::function<int()>& f) {
    return f();
  }
  return 0;
}
