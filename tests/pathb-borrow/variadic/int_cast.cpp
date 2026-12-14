// EXIT: 3
// DIAG: expression p2i
// An integer that holds a local's address would be a scalar tail naming local storage. The pointer-to-integer
// conversion is refused (the IR has no form for it), so no checked integer carries a local address: the premise of
// the scalar rule.
#include <stdio.h>
int main() {
  char buf[4] = "ab";
  long v = (long)buf;
  printf("%ld\n", v);
  return 0;
}
