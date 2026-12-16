// EXIT: 0
// With a positive count snprintf always writes its first byte (a character or the terminator).
#include <stdio.h>
int main() {
  char buf[16];
  snprintf(buf, sizeof buf, "%d", 42);
  return buf[0] == '4' ? 0 : 1;
}
