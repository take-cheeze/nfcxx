// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A std::vector<int *> built from an initializer_list keeps the pointers in the list: the address of a local would be kept by the
// vector, so the template gives the constructor no contract for a pointer element (the call is refused).
#include <vector>
static int f() {
  int x = 1;
  std::vector<int *> v{&x};
  return *v[0];
}
int main() { return f(); }
