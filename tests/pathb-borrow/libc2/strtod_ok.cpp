// EXIT: 0
#include <stdlib.h>
int main() {
  char buf[8] = {'1', '.', '5', 0};
  char *end = nullptr;
  double d = strtod(buf, &end);
  float f = strtof(buf, nullptr);
  return *end == 0 && d == 1.5 && f == 1.5f ? 0 : 1;
}
