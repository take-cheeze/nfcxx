// EXIT: 1
// DIAG: main: uninitialized: buf
#include <limits.h>
#include <stdlib.h>
int main() {
  char buf[PATH_MAX];
  return realpath(".", buf) != nullptr;
}
