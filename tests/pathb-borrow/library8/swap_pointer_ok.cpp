// EXIT: 0
// std::swap of two `void *` variables that hold external memory (heap objects): each takes the pointer the other held. (A pointer to a local
// is refused, see swap_pointer_local_refused.cpp: `loaded` moves a pointer within its object, which the checker states only for external,
// owned and array pointers.)
#include <cstdlib>
#include <utility>
static int f() {
  void *p = std::malloc(8);
  void *q = std::malloc(16);
  std::swap(p, q);
  std::free(p);
  std::free(q);
  return 0;
}
int main() { return f(); }
