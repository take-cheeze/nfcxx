// EXIT: 0
#include <stdlib.h>
#include <string>
int main() {
  std::string s = "12x";
  char *end;
  unsigned long v = strtoul(s.c_str(), &end, 10);
  return *end == 'x' && v == 12 ? 0 : 1;
}
