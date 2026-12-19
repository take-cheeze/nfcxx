// EXIT: 3
// DIAG: refused: read of bytes a string write may not have initialized
// A byte after the first may or may not be written, depending on the format: reading it is neither known to be
// initialized nor known not to be.
#include <stdio.h>
int main() {
  char buf[16];
  snprintf(buf, sizeof buf, "%d", 42);
  return buf[3];
}
