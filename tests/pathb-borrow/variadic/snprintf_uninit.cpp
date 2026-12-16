// EXIT: 1
// DIAG: uninitialized: buf[12..13]
// snprintf writes at most its count, and which bytes it reaches depends on the format: a weak update. A byte past the
// count is never written, so reading it from a buffer that was not zeroed first is an uninitialized read.
#include <stdio.h>
int main() {
  char buf[16];
  snprintf(buf, 8, "%d", 42);
  return buf[12];
}
