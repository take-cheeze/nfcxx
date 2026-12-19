// EXIT: 3
// DIAG: a std::function built from a closure that holds references needs one known local place
// A closure that holds references built straight into the result.
#include <functional>
std::function<int()> make() {
  int x = 1;
  return [&x] { return x; };
}
int main() { return make()(); }
