// EXIT: 3
// DIAG: a std::function built from a closure that holds references needs one known local place
// [&x] keeps the address of x: a std::function holding it and returned dangles. The closure holds a reference, so the function may
// only be a local of the frame: built into the result it is refused.
#include <functional>
static std::function<int()> make() {
  int x = 5;
  return [&x]() { return x; };
}
int main() { return make()(); }
