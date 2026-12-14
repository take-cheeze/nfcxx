// EXIT: 3
// DIAG: variadic pointer argument may name local storage
// A %s tail that points into a local array: printf reads the array, so the call is refused.
#include <stdio.h>
int main() {
  char buf[4] = "ab";
  printf("%s\n", buf);
  return 0;
}
