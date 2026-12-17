// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A struct captured by value that itself holds a pointer is not plain.
#include <functional>
struct H { int *p; };
static std::function<int()> make() {
  int x = 5;
  H h{&x};
  return [h]() { return *h.p; };
}
int main() { return make()(); }
