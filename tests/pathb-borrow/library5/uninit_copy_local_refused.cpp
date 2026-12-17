// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// The free-standing uninitialized copy has no contract (any destination, local or heap, is refused); a local buffer was the first case rejected.
#include <memory>
static int f() {
  const long a[2] = {1, 2};
  long buf[2];
  std::uninitialized_copy(a, a + 1, buf);
  return (int)buf[0];
}
int main() { return f() > 100; }
