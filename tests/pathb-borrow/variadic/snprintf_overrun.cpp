// EXIT: 3
// DIAG: local access is outside its storage range
// A constant count past the buffer: snprintf may write that far, so the call is refused.
#include <stdio.h>
int main() {
  char buf[8] = {};
  snprintf(buf, 16, "%d", 42);
  return buf[0];
}
