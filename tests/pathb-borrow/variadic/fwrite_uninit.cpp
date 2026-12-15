// EXIT: 1
// DIAG: uninitialized: buf
// fwrite reads all size * n bytes: one of them was never written.
#include <stdio.h>
int main() {
  char buf[8];
  buf[0] = 'x';
  fwrite(buf, 1, 2, stdout);
  return 0;
}
