// EXIT: 3
// DIAG: a std::function that holds references of this frame is copied where the checker cannot follow it
// Returning the function: the copy into the result would keep the address of a local.
#include <functional>
std::function<int()> make() {
  int x = 1;
  std::function<int()> f = [&x] { return x; };
  return f;
}
int main() { return make()(); }
