// EXIT: 1
// DIAG: main: use-after-scope: buf
// The end pointer points into the parsed string, so it dies with it.
#include <stdlib.h>
int main() {
  char *end = nullptr;
  unsigned long v = 0;
  {
    char buf[8] = {'1', '2', 0};
    v = strtoul(buf, &end, 10);
  }
  return *end + static_cast<int>(v);
}
