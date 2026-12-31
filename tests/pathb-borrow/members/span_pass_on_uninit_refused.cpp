// The same with a buffer whose tail is not initialized: the callee's callee may read it, so the call is refused.
// EXIT: 3
// DIAG: refused: string or counted argument may read bytes not known to be initialized
// ALL: 3
#include <cstring>
int tail_cmp(const char *s, unsigned long i) { return memcmp(s + i, "ab", 2); }
int main() {
  char b[8];
  b[0] = 'x';
  return tail_cmp(b, 2);
}
