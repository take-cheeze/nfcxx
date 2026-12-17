// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// std::uninitialized_copy into raw storage has no contract: the destination's extent and liveness cannot be stated (a 1-element block
// written with 3 elements, or a freed block, would be accepted). Only the vector constructors, whose destination is the vector's own new
// allocation, are described.
#include <memory>
#include <new>
#include <string>
static int f() {
  const long a[3] = {1, 2, 3};
  long *p = static_cast<long *>(::operator new(3 * sizeof(long)));
  std::uninitialized_copy(a, a + 2, p);
  long n = p[0];
  ::operator delete(p);
  return (int)n;
}
int main() { return f() > 100; }
