// EXIT: 1
// DIAG: uninitialized
// A scalar tail is still read: an uninitialized one is an error, as for any value argument.
#include <stdio.h>
int main() {
  int y;
  printf("%d\n", y);
  return 0;
}
