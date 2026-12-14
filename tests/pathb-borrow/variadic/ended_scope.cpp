// EXIT: 3
// DIAG: variadic pointer argument may name local storage
// A pointer into a scope that has ended is still a local place for this call: printf reads through it.
#include <stdio.h>
int main() {
  const char *p = "x";
  {
    char b[4] = "ab";
    p = b;
  }
  printf("%s\n", p);
  return 0;
}
