// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A pointer loaded from a global is external memory: no local address can be stored there (the escape rule), so the
// %s tail names no local storage.
#include <stdio.h>
static const char *msg = "hi";
int main() {
  printf("%s\n", msg);
  return 0;
}
