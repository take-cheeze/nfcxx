// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// The same capture in a std::function that does not leave the frame is refused as well: the object would hold a local's address.
#include <functional>
static int f() {
  int x = 5;
  std::function<int()> g = [&]() { return x; };
  return g();
}
int main() { return f(); }
