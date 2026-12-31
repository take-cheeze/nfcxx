// EXIT: 1
// DIAG: main: inactive-loan: &_ZNSt6vectorIPK1USaIS2_EEixEm
// The contract hides no lifetime of the program's own: an element of the vector, used after the vector ended, is still reported.
#include <vector>
struct U { int v; };
U g;
int main() {
  const U **p;
  {
    std::vector<const U *> v{&g, nullptr};
    p = &v[0];
  }
  return *p ? 0 : 1;
}
