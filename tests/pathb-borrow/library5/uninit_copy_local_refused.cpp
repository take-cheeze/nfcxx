// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
// The destination of an uninitialized copy is raw storage that is external or owned by a place: a local buffer is refused (the
// objects built there would not be seen by the drop obligations).
#include <memory>
static int f() {
  const long a[2] = {1, 2};
  long buf[2];
  std::uninitialized_copy(a, a + 1, buf);
  return (int)buf[0];
}
int main() { return f() > 100; }
