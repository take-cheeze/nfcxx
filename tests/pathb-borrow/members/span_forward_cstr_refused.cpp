// The same for a callee that reads up to a terminator (strlen): the wrapper's argument is a span.
// EXIT: 3
// DIAG: refused: string or counted argument may read bytes not known to be initialized
// ALL: 3
#include <cstring>
unsigned long len(const char *s) { return strlen(s); }
int main() {
  char b[8];
  b[0] = 'a';
  return (int)len(b);
}
