// EXIT: 3
// DIAG: external-only call argument may name local storage
// The format is read through its whole NUL-terminated extent, which a local buffer's contract would have to state.
#include <stdio.h>
int main() {
  char fmt[4] = "%d\n";
  printf(fmt, 3);
  return 0;
}
