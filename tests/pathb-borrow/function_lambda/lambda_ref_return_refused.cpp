// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// [&x] keeps the address of x: a std::function holding it and returned dangles. The constructor from a callable is described only
// for a closure of plain data, so the call is refused.
#include <functional>
static std::function<int()> make() {
  int x = 5;
  return [&x]() { return x; };
}
int main() { return make()(); }
