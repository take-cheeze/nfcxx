// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// Copying `const long` elements into storage for std::reference_wrapper<const long> keeps the address of each source element: the
// destination's element type is not the source's, so no contract applies.
#include <functional>
#include <memory>
#include <new>
static int f() {
  const long a[2] = {1, 2};
  using R = std::reference_wrapper<const long>;
  R *p = static_cast<R *>(::operator new(2 * sizeof(R)));
  std::uninitialized_copy(a, a + 1, p);
  long n = p[0].get();
  ::operator delete(p);
  return (int)n;
}
int main() { return f() > 100; }
