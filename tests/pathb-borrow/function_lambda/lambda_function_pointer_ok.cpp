// EXIT: 0
// A function pointer is a code address, not a local's: it may be captured (the body here does not call it: an indirect call is
// refused when the lambda body, which the contract does not check, is itself checked).
#include <functional>
static int twice(int a) { return a * 2; }
static std::function<int()> make() {
  int (*p)(int) = twice;
  return [p]() { return p != nullptr ? 4 : 0; };
}
int main() { return make()() == 4 ? 0 : 1; }
