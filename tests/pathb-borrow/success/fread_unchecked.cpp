// EXIT: 1
// DIAG: uninitialized: h
// The result of fread is not tested: it may have read nothing, so the bytes may be uninitialized.
#include <stdio.h>
int main() {
  unsigned char h[4];
  fread(h, 1, 4, stdin);
  return h[0];
}
