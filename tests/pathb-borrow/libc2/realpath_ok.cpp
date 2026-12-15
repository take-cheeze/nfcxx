// EXIT: 0
// realpath writes up to PATH_MAX bytes of its buffer, a write argument of that size: the buffer is zeroed first.
#include <limits.h>
#include <stdlib.h>
int main() {
  char buf[PATH_MAX] = {};
  char *r = realpath(".", buf);
  return r != nullptr && buf[0] == '/' ? 0 : 1;
}
