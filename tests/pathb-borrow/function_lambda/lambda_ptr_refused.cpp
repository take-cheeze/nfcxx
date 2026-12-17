// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A captured pointer to a local: the function keeps the pointer.
#include <functional>
static std::function<int()> make() {
  int x = 5;
  int *p = &x;
  return [p]() { return *p; };
}
int main() { return make()(); }
