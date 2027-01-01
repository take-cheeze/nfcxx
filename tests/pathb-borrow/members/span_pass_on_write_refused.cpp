// A moved pointer passed on to a callee that writes (memset): a span is read only, so the function has no summary.
// EXIT: 3
// DIAG: refused:
// ALL: 3
#include <cstring>
void clear_tail(char *s, unsigned long i) { memset(s + i, 0, 2); }
int main() {
  char b[8] = "xxab";
  clear_tail(b, 2);
  return b[2];
}
