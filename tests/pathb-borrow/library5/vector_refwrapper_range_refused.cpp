// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A std::reference_wrapper<const long> built from a `const long *` range keeps the address of each source element: the element type
// is not the source's, so the template (which requires the same type) gives no contract.
#include <functional>
#include <vector>
static int f() {
  const long a[2] = {1, 2};
  std::vector<std::reference_wrapper<const long>> v(a, a + 1);
  return (int)v[0].get();
}
int main() { return f(); }
