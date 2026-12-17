// EXIT: 0
// std::uninitialized_copy of scalars or std::strings into raw storage the program owns (operator new): the destination is `heap`
// (external memory), the source range is read and not kept.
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
