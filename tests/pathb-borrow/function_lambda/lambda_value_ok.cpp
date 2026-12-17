// EXIT: 0
// A std::function built from a lambda that captures a plain value (an int) by value keeps nothing that could be a local's
// address: it may be returned and called after the local it was copied from is gone.
#include <functional>
static std::function<int()> make() {
  int x = 5;
  return [x]() { return x + 1; };
}
int main() { return make()() == 6 ? 0 : 1; }
