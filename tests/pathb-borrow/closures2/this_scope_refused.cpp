// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A std::function made from a local object that ends before the call.
#include <functional>
struct C {
  int v = 1;
  std::function<int()> mk() { return [this]() { return v; }; }
};
int main() {
  std::function<int()> f;
  {
    C c;
    f = c.mk();
  }
  return f();
}
