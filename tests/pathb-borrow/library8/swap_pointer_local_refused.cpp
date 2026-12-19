// EXIT: 3
// DIAG: refused: pointer arithmetic requires a local array object
// A swap of pointers to locals has no contract that keeps their provenance: refused rather than accepted with a lost one.
#include <utility>
static int f() {
  int a = 1, b = 2;
  void *p = &a;
  void *q = &b;
  std::swap(p, q);
  return *static_cast<int *>(p) + *static_cast<int *>(q) - 3;
}
int main() { return f(); }
