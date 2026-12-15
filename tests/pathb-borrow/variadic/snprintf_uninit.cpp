// EXIT: 1
// DIAG: uninitialized: buf
// snprintf writes at most its count, and which bytes it reaches depends on the format: a weak update that initializes
// none of them. Reading the buffer that was not zeroed first is an uninitialized read.
#include <stdio.h>
int main() {
  char buf[16];
  snprintf(buf, sizeof buf, "%d", 42);
  return buf[0];
}
