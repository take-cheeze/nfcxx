// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A function pointer field is not plain: a pointer cast can put a data address in one (see fnptr_cast_refused.cpp).
#include <functional>
static int twice(int a) { return a * 2; }
static std::function<int()> make() {
  int (*p)(int) = twice;
  return [p]() { return p != nullptr ? 4 : 0; };
}
int main() { return make()() == 4 ? 0 : 1; }
