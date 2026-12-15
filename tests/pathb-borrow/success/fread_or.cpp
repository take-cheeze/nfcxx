// EXIT: 1
// DIAG: uninitialized: h
// The right operand of || runs when fread failed: its read of the buffer is reported.
#include <stdio.h>
int main() {
  unsigned char h[4];
  bool ok = fread(h, 1, 4, stdin) == 4 || h[0] == 1;
  return ok;
}
