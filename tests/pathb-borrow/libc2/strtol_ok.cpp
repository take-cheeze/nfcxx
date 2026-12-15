// EXIT: 0
// strtoul stores a pointer into its string through the end pointer, or nothing when it is null (scripts/pathb-libc.effects).
#include <stdlib.h>
int main() {
  char buf[8] = {'1', '2', 'x', 0};
  char *end = nullptr;
  unsigned long a = strtoul(buf, &end, 10);
  unsigned long b = strtoul(buf, nullptr, 10);
  long c = strtol(buf, &end, 0);
  long long d = strtoll(buf, nullptr, 16);
  return *end == 'x' && a == b && c == (long)a && d != 0 ? 0 : 1;
}
