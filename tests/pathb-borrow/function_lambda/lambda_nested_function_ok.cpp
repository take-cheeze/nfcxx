// EXIT: 0
// A std::function captured by value inside another lambda: its contents came in only through the checked constructors.
#include <functional>
static std::function<int()> make() {
  int x = 3;
  std::function<int()> inner = [x]() { return x; };
  return [inner]() { return inner() + 1; };
}
int main() { return make()() == 4 ? 0 : 1; }
