// The program's own operator new and delete, which count in a global, and the atomic builtins with their results dropped.
#include <stdlib.h>
static int live, flags;
void *operator new(unsigned long n) { live++; return malloc(n); }
void operator delete(void *p) noexcept { live--; free(p); }
void operator delete(void *p, unsigned long) noexcept { live--; free(p); }
int main() {
  int *p = new int(3);
  int v = *p + live;
  delete p;
  __atomic_fetch_or(&flags, 5, __ATOMIC_SEQ_CST);
  int f = __atomic_fetch_and(&flags, 4, __ATOMIC_SEQ_CST);
  return v == 4 && live == 0 && f == 5 ? 0 : 1;
}
