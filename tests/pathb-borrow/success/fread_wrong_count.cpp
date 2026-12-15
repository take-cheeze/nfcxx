// EXIT: 1
// DIAG: uninitialized: h
// fread returning 3 of 4 items is not success: the fourth byte may be unwritten.
#include <stdio.h>
int main() {
  unsigned char h[4];
  if (fread(h, 1, 4, stdin) == 3) return h[3];
  return 0;
}
