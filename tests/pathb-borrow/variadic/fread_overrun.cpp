// EXIT: 3
// DIAG: local access is outside its storage range
// 4 items of 4 bytes do not fit an 8-byte buffer: fread may write that far, so the call is refused.
#include <stdio.h>
int main() {
  char buf[8] = {};
  fread(buf, 4, 4, stdin);
  return buf[0];
}
