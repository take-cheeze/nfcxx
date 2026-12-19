// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// The range constructor over `int *const *` copies pointers: refused for the same reason.
#include <vector>
static int f() {
  int x = 1;
  int *const arr[2] = {&x, &x};
  std::vector<int *> v(arr, arr + 1);
  return *v[0];
}
int main() { return f(); }
