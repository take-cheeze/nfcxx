// EXIT: 3
// DIAG: variadic pointer argument may name local storage
// %n writes through its tail pointer; a local counter is refused, as its storage is not an external place.
#include <stdio.h>
int main() {
  int n = 0;
  printf("abc%n\n", &n);
  return n;
}
