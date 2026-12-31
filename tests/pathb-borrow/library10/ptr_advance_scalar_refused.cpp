// EXIT: 3
// DIAG: refused: pointer arithmetic requires a local array object
// A pointer to one int has nowhere to move to: refused at the call, as `p + 1` is.
#include <iterator>
int main() {
  int x = 1;
  const int *p = &x;
  std::advance(p, 1);
  return *p;
}
